"""Pure-Python 7.0 TCP Game Gateway for Milestone 1 (Login -> Bridge idle)."""

from __future__ import annotations

from dataclasses import dataclass
import base64
import json
from pathlib import Path
import socket
import socketserver
import threading
import time
from typing import Callable

from .handlers_b2 import B2_HANDLERS, login_pushes, theme_override  # noqa: E402
from .handlers_b3 import avatar_data_rsp, equipment_data_rsp, team_data_rsp  # noqa: E402
from .save70 import SAVE as _SAVE70  # noqa: E402
from . import wiki70 as _WIKI70  # noqa: E402
from .player_state import PlayerState
from .proto70 import (
    CMD,
    CMD_NAME,
    decode_fields,
    encode_message,
    extract_frames,
    pack_frame,
    packed_u32,
)

DAY_SECONDS = 86400
DAY_OFFSET_CST = 4 * 3600  # Daily reset 04:00 UTC+8 (20:00 UTC)

# Captured 7.0 WorldMapDataRsp payload verbatim from
# inputs/ref-7.0-offline-new/.../Handlers/GetWorldMapDataReqHandler.cs
WORLD_MAP_BLOB = bytes.fromhex(
    "0800121c080110c0c4f4eb0418bffbaad60720002800300038c0c4f4eb044001"
    "121c080210c0c4f4eb0418bffbaad60720002800300038c0c4f4eb044002"
    "121c080310c0c4f4eb0418bffbaad6072019281e300038c0c4f4eb044003"
    "121c080410c0c4f4eb0418bffbaad60720002800300138c0c4f4eb044004"
    "121c080510c0c4f4eb0418bffbaad60720002800300138c0c4f4eb044005"
    "121c080610c0c4f4eb0418bffbaad607200f2858300138c0c4f4eb044006"
    "121c080710c0c4f4eb0418bffbaad607201e2828300138c0c4f4eb044007"
    "121c080810c0c4f4eb0418bffbaad60720002800300138c0c4f4eb044008"
    "121c080910c0c4f4eb0418bffbaad60720002800300138c0c4f4eb044009"
    "121c080a10c0c4f4eb0418bffbaad60720002800300138c0c4f4eb04400a"
    "121c080b10c0c4f4eb0418bffbaad60720002800300138c0c4f4eb04400b"
    "121c080c10c0c4f4eb0418bffbaad60720002800300138c0c4f4eb044031"
    "121e08bb1010a099aae90518bffbaad6072014286330cd0138a099aae9054079"
    "121d081210c0c4f4eb0418bffbaad60720322863300138c0c4f4eb04409e02"
    "121e08ad1110a092c3800618bffbaad607200f2858300138a092c3800640b302"
    "121e08db1110c0e494a30618bfa2f2a40620002800307a38c0e494a306408103"
)

MAIN_DATA_TYPES = [
    2, 3, 4, 5, 6, 7, 8, 9, 14, 16, 17, 18, 19, 20, 21, 22,
    23, 24, 26, 27, 28, 29, 30, 31, 32, 33, 35, 36, 37, 38, 39,
]

# 7.0 客户端启动后会发 GetClientDataReq(type, id) 取「客户端侧存档块」。
# server-v2 的做法（Server\Handlers\GetClientDataReqHandler.cs）：按 (Type,Id) 查库，
# 命中回 SUCC + client_data_list，未命中回 NOT_FOUND(2)。
# 下面 4 份 data 直接取自参考实现自带的存档库
# （server-v2\run\data\pemukul.sqlite 的 ClientDatas 表，OwnerUid=1002，Id=0 那几行）：
#   type=3  CLIENT_DATA_WORLDMAP          id=0
#   type=5  CLIENT_DATA_AUGMENT_PERFORMANCE id=0
#   type=6  CLIENT_DATA_AVATAR            id=0   （已拥有角色 id 列表）
#   type=10 CLIENT_DATA_AVATAR_TUTORIAL   id=0   （新手引导/序章进度，缺它客户端会重新走序章）
CLIENT_DATA_ROWS: dict[tuple[int, int], bytes] = {
    (3, 0): base64.b64decode(
        "CNqzltcGEAEQAhADEAQQBRAGEAcQCBAJEAoQCxAMEA0QDhAPEBIQExAUEBUQFhAXEBgQGRAaEBsQHBAd"
        "ECQQHxAQECAQIhARECUQIRgBGAIYAxgEGAUYBhgHGA4YDxgRGBUYCBgJGAoYCxgMGA0oASiRAygC"
    ),
    (5, 0): base64.b64decode("CCAIJAgs"),
    (6, 0): base64.b64decode(
        "CMkaCLsCCM4BCGkIygUInAMIzQEIaghxCJQDCL0CCLkCCJ0YCLkXCI0VCP0RCJoRCMkFCMgFEKUG"
    ),
    (10, 0): base64.b64decode("GgoIBxB/EIABEIEB"),
}

# server-v2 GetFinishGuideDataReqHandler 的默认区间（运行目录 guide_cgpad.txt 可覆盖）：
# guide_id_list 里放的其实是被当成「已解锁 CG」的 CgID；7.0 的 CgID 从 50001 起，
# 旧 40001-50000 段整体后移，所以直接按 40001-61000 整段回。
GUIDE_ID_FROM = 40001
GUIDE_ID_TO = 61000

# PlayerLoginRsp.cg_type 的真实枚举（client proto.cs `enum CGType` =
#   CG_NONE=0 / CG_START=1 / CG_SEVEN_CHAPTER=2；
# server-v2 Common.Resources.Proto\CGType.cs 同序）。
#
# 2026-11-16 定位：本网关此前恒发 `9: 1`（= CG_START），
# 而 server-v2 PlayerLoginReqHandler.cs:25 的写法是
#   CgType = user.IsFirstLogin ? CGType.CgStart : CGType.CgSevenChapter
# 参考存档库 pemukul.sqlite 的 Users.payload(uid=1002) 里 `IsFirstLogin = False`，
# 也就是「老账号」走 CG_SEVEN_CHAPTER。CG_START 会让客户端把这次登录当成
# 全新账号：先播开场 PV，再走 GameEntryPageContext.TryGetLoginLevelData -> StartLevel()
# 自动进序章 10101。这正是「关卡全 is_done + CG 全解锁」仍然重播序章的原因。
CG_TYPE_NONE = 0
CG_TYPE_START = 1
CG_TYPE_SEVEN_CHAPTER = 2

# 舰桥（主界面）主题 id 语义 —— 依据
#   server-v2\Common\Common.Database\WarshipSettings.cs      （DefaultWarshipIds / Ensure）
#   server-v2\Common\Common.Database\UserScheme.cs:57        （WarshipId，int，新号 = 0）
#   server-v2\run\Resources\ExcelOutputAsset\EntryThemeData.json
#
# EntryThemeData.json 顺序即数组下标（= 主题序号），关键三条：
#   [0] Display=true , SpaceShipConfigID=0      , ThemeBGLarge=SpriteOutput/SpaceShip/Bg/Bg01
#       -> **默认休伯利安号舰桥**
#   [1] Display=false, SpaceShipConfigID=400001 , ThemeUIConfig=100
#       ThemeBGLarge=SpriteOutput/LevelDetailPic/ScenePicArcCity09
#       -> **不出现在舰桥选择列表里的特殊主题**；客户端把它当活动格纳库场景加载
#          （2026-11-16 实测：把它写进 WarshipThemeData.warship_id 后主界面直接变成
#           EVA 初号机格纳库，见 docs\DEV-LOG.md [2026-11-16 16:0x] 条目）
#   [6] Display=true , SpaceShipConfigID=400006
#
# 参考实现给出来的常规舰桥列表（WarshipSettings.DefaultWarshipIds）：
DEFAULT_WARSHIP_IDS = (0, 400002, 400003, 400004, 400006)

# WarshipThemeData 字段编号（server-v2 Common.Resources.Proto\WarshipThemeData.cs）
#   1 warship_id / 2 component_list / 3 bgm_play_mode / 4 is_weather_fixed / 5 weather_idx
# 注意 4 是 is_weather_fixed（不是 weather_idx），5 才是 weather_idx ——
# 旧代码写成 `{1:id, 3:0, 4:True, 5:1}` 等于「锁定天气，WeatherID=1」，语义上没错但优先级被写死。
WARSHIP_WEATHER_FIXED_DEFAULT = False   # WarshipSettings.Ensure(): IsWeatherFixed=false -> 走实时天气
WARSHIP_WEATHER_IDX_DEFAULT = 1         # WarshipSettings.Ensure(): WeatherIdx=1（仅固定天气时用）


@dataclass
class GatewayConfig:
    """Configuration for the 7.0 TCP Gateway."""

    port: int = 16100
    uid: int = 700001
    # 出站帧 offset 12 的 uid 字段。参考实现（server-v2 Packet.cs:90）恒写 0，
    # 7.0 真客户端 599 包实测接受；如需排查可置为 True 让它写 cfg.uid。
    send_uid_in_header: bool = False
    nickname: str = "开源免费"
    region_name: str = "bh70-local"
    token: str = "offline-token-70"
    keepalive_interval: float = 10.0
    # 建连后多久没收到首帧就告警（用于区分「没连上」/「连上不发帧」）
    first_frame_timeout: float = 15.0
    # 关卡表（levelId -> maxProgress）。由 patches/step4/stage_table.py 生成；
    # 有它就按 server-v2 的做法把「全部关卡」以 is_done 下发（客户端据此跳过序章/1-1）。
    stage_table: Path | None = None
    # PlayerLoginRsp 的两个「新手/老号」判定字段，语义见 CG_TYPE_* 注释。
    # 默认值 = 参考实现里那个老账号（pemukul.sqlite uid=1002, IsFirstLogin=False），
    # 即：不播开场 PV、不自动进序章 10101，直接进舰桥。
    is_first_login: bool = False
    cg_type: int = CG_TYPE_SEVEN_CHAPTER
    # 主界面用的舰桥主题 id（GetMainDataRsp.warship_theme 与 GetWarshipDataRsp 必须一致）。
    # 0 = EntryThemeData[0] 默认休伯利安号舰桥；改成 400001 就是 EVA 初号机活动格纳库
    # （Display:false 的特殊主题，见 DEFAULT_WARSHIP_IDS 上方的注释）。
    warship_id: int = 0
    # 试用舰桥 SampleId。参考实现恒为 410002；它只往「舰桥列表」里塞一条试用项，
    # **不会**改变主界面实际加载的场景。0 = 关闭（不下发试用项）。
    trial_warship_id: int = 0
    weather_fixed: bool = WARSHIP_WEATHER_FIXED_DEFAULT
    weather_idx: int = WARSHIP_WEATHER_IDX_DEFAULT
    log_path: Path | None = None
    state: PlayerState | None = None


def _next_day_begin(now: int) -> int:
    # 04:00 UTC+8 = 20:00 UTC
    base = ((now + 8 * 3600 - DAY_OFFSET_CST) // DAY_SECONDS) * DAY_SECONDS - (8 * 3600 - DAY_OFFSET_CST)
    return base + DAY_SECONDS


def _first_uint(fields: dict[int, list[int | bytes]], tag: int, default: int = 0) -> int:
    vals = fields.get(tag)
    if vals and isinstance(vals[0], int):
        return vals[0]
    return default


def _first_str(fields: dict[int, list[int | bytes]], tag: int, default: str = "") -> str:
    vals = fields.get(tag)
    if vals and isinstance(vals[0], bytes):
        return vals[0].decode("utf-8", "replace")
    return default


# 客户端 WeatherType -> ThemeWeatherConfig.WeatherID（对齐 server-v2 WarshipSettings.WeatherIdOf）
#   1=晴 2=多云 3=阴 4=雨 5=雪 6=风 7=雷 8=极端
_WEATHER_IDX_OF = {1: 1, 2: 2, 3: 2, 4: 7, 5: 2, 6: 2, 7: 3, 8: 3}


def _auto_weather_idx(cfg: "GatewayConfig") -> int | None:
    """自动天气模式下，把「实时观测到的天气」映射成客户端场景用的 weather_idx。

    为什么必须做这一步：客户端主界面的天气场景是拿 WarshipThemeData.WeatherIdx
    去查 ThemeWeatherConfig 的，它**几乎不主动拉 /game_weather/**。
    所以只把 is_weather_fixed 置 false 是不够的，还得把映射后的 idx 一起发下去。
    """
    if cfg.state is None:
        return None
    try:
        ws = cfg.state.gm_config('weather_settings', {}) or {}
        if ws.get('mode') != 'auto':
            return None
        cond = int((cfg.state.gm_weather() or {}).get('condition') or 1)
        return _WEATHER_IDX_OF.get(cond, 1)
    except Exception:
        return None


def _warship_theme(cfg: GatewayConfig, warship_id: int) -> bytes:
    """组装一份 WarshipThemeData（字段编号见 WarshipThemeData.cs）。

    主界面天气有**三处**下发 WarshipThemeData（server-v2 WarshipSettings.ThemeOf 注释）：
      1. GetMainDataRsp.warship_theme   —— 登录第一帧就用它
      2. GetWarshipDataRsp.warship_list —— 进舰桥页面时补
      3. SetWarshipRsp（内含一份 GetMainDataRsp）—— 切舰桥时
    三处必须读同一份数据，否则会出现「登录闪一下雷，切舰桥又变回来」。
    """
    # 自动天气：用实时观测值映射出的 idx，覆盖固定天气（对齐 PC 的 WeatherIdOf）
    auto_idx = _auto_weather_idx(cfg)
    if auto_idx is not None:
        return encode_message({1: warship_id, 3: 0, 4: False, 5: auto_idx})

    # 运行期用 SetWarshipSettingReq 改过的主题优先（不写回存档，进程内有效）
    saved = cfg.state.gm_theme() if cfg.state is not None else None
    if saved is not None and warship_id == saved['warship_id']:
        return encode_message({1: warship_id, 3: 0, 4: bool(saved['weather_fixed']), 5: saved['weather_idx']})
    ov = theme_override(warship_id)
    if ov is not None:
        return encode_message({
            1: warship_id,
            3: int(ov["bgm_play_mode"]),
            4: bool(ov["is_weather_fixed"]),
            5: int(ov["weather_idx"]),
        })
    return encode_message(
        {
            1: warship_id,              # warship_id
            3: 0,                       # bgm_play_mode
            4: bool(cfg.weather_fixed),  # is_weather_fixed
            5: int(cfg.weather_idx),     # weather_idx
        }
    )


def _warship_id_list(cfg: GatewayConfig) -> list[int]:
    """GetWarshipDataRsp 要下发的舰桥 id 列表。

    「解锁全部舰桥外观」：直接发 EntryThemeItemData 的全量外观 id（400001..401999，19 个）
    + 0（默认休伯利安）。以前只发 server-v2 的 5 个默认值，其余外观即便拥有也切不了。
    当前主题若不在列表里，补到最前面，避免客户端查不到而回落。
    """
    ids = [0] + [int(i) for i in _WIKI70.WARSHIP_ITEM_IDS if int(i) != 0]
    saved = cfg.state.gm_theme() if cfg.state is not None else None
    current = saved['warship_id'] if saved is not None else cfg.warship_id
    if int(current) not in ids:
        ids.insert(0, int(current))
    return ids


def _build_main_data(cfg: GatewayConfig, now: int) -> bytes:
    """主界面数据（对齐 server-v2 GetMainDataReqHandler）。

    以前这里是硬编码假桩（水晶 2000 / 金币 100000 / 体力 160 / 类型表 1 项），
    真机上表现为「水晶永远 2000、体力 160」，与本轮全量存档（uid=1002）不符。
    现在全部改读 save70：
      Nickname=user.Nick / Hcoin=user.Hcoin / Stamina=user.Stamina /
      Scoin=Material[id=100].Num / LevelLockId=2（88 级→终极区）/ TypeLists=31 项 / is_all=True
    `解析中` 就是 uid=1002 存档里的昵称本身（不是加载进度），这里如实下发。
    """
    from .save70 import SAVE as _S

    user = _S.user if _S.available else {}
    nick = str(user.get("Nick") or user.get("Name") or cfg.nickname)
    persisted = cfg.state.player(now) if cfg.state is not None else None
    hcoin = int(persisted['hcoin'] if persisted is not None else user.get("Hcoin") or 0)
    from .player_state import player_level
    level, level_exp = player_level(persisted['exp'] if persisted is not None else int(user.get('Exp') or 0))
    stamina = int(persisted['stamina'] if persisted is not None else user.get("Stamina") or 0)
    materials = cfg.state.materials() if cfg.state is not None else _S.materials()
    scoin = next((int(mo.get("Num") or 0) for mo in materials if int(mo.get("Id") or 0) == 100), 0)
    leader = 101
    try:
        ids = _S.avatar_ids()
        leader = int(user.get("AssistantAvatarId") or 0) or (ids[0] if ids else 101)
    except Exception:
        pass

    register_time = int(user.get("CreatedAt") or 0)      # 0 = 1970-01-01，与参考版一致
    total_login_days = max(1, (now - register_time) // 86400 + 1) if register_time else max(1, now // 86400 + 1)
    birthday = int(user.get("BirthDate") or 0)

    warship_avatar = encode_message({1: leader, 2: 0})
    saved_theme = cfg.state.gm_theme() if cfg.state is not None else None
    warship_theme = _warship_theme(cfg, saved_theme['warship_id'] if saved_theme is not None else cfg.warship_id)
    chatworld_info = encode_message({1: False, 2: 0})
    prefs = cfg.state.player_prefs() if cfg.state is not None else {
        'frame_id': 200001, 'custom_head_id': 0, 'pendant_id': 350005, 'self_desc': '',
    }
    # 佩戴的勋章：24 = on_medal_id（旧字段），43 = on_medal（客户端真正读的那个对象）
    on_medal = cfg.state.on_medal_id() if cfg.state is not None else 0
    if cfg.state is not None:
        prof = cfg.state.profile_prefs()
        if prof['nickname']:
            nick = prof['nickname']
        if prof['assistant_avatar_id']:
            leader = prof['assistant_avatar_id']
        w1, w2 = cfg.state.warship_avatar()
        if w1 > 0:
            warship_avatar = encode_message({1: w1, 2: w2})
            leader = w1          # 舰桥看板娘 = assistant_avatar_id(19)，与 warship 保持一致
        elif prof['assistant_avatar_id']:
            register_time = int(user.get("CreatedAt") or 0)      # 0 = 1970-01-01，与参考版一致
    total_login_days = max(1, (now - register_time) // 86400 + 1) if register_time else max(1, now // 86400 + 1)
    birthday = int(user.get("BirthDate") or 0)

    warship_avatar = encode_message({1: leader, 2: 0})
    return encode_message(
        {
            1: 0,                                    # retcode
            2: nick,                                 # nickname
            3: level,
            4: level_exp,
            5: hcoin,                                # hcoin
            6: scoin,                                # scoin
            7: stamina,                              # stamina
            8: persisted['stamina_recover_left_time'] if persisted is not None else 360,
            9: 360,                                  # stamina_recover_config_time
            14: 3000,                                # equipment_size_limit
            16: prefs['self_desc'],              # self_desc（空串时客户端显示自己的默认语，保持默认即可）
            17: 0,                                   # pay_hcoin
            18: hcoin,                               # free_hcoin
            19: leader,                              # assistant_avatar_id
            20: True,                                # is_allow_cost_senior_equip_on_cur_device
            21: birthday,                            # birthday
            24: on_medal,                            # on_medal_id（旧字段，顺带）
            43: encode_message({1: on_medal}) if on_medal else None,   # on_medal（客户端真正读的）
            39: total_login_days,                    # total_login_days（缺这个会被当新号）
            40: register_time,                       # register_time
            27: prefs['frame_id'],                   # use_frame_id
            28: True,                                # is_all
            32: prefs['pendant_id'],                 # on_phone_pendant_id
            35: (cfg.state.gm_config('abyss_lock', 0) or (2 if level >= 81 else 1)) if cfg.state else 2,
            37: warship_avatar,
            38: prefs['custom_head_id'],             # custom_head_id
            41: warship_theme,
            44: MAIN_DATA_TYPES,                     # server-v2 GetMainDataReqHandler
        }
    )


def _build_avatar_data() -> bytes:
    """初始角色：白练（avatar_id=101）。

    关键点：**不能**声明 weapon_unique_id / stigmata_unique_id / dress_id 指向不存在的物品。
    2026-11-16 实测：之前这里写 `weapon_unique_id=1`（field 6）而装备列表为空，
    客户端 `WeaponDataItem..ctor(uid=1, weaponID=?)` 查不到武器 → NullReferenceException，
    栈顶是 `StorageModule.OnGetEquipmentDataRsp`，随后大厅流程停住（黑屏）。
    参考实现 server-v2 的存档里 Equipments.Data 为空，角色也不带武器，这里与之对齐。
    """
    avatar = encode_message(
        {
            1: 101,   # avatar_id
            2: 4,     # star
            3: 80,    # level
            4: 0,     # exp
            5: 0,     # fragment
            19: 0,    # sub_star
        }
    )
    return encode_message({1: 0, 2: avatar, 3: True})


def _build_equipment_data() -> bytes:
    """装备/材料：**不塞伪造武器**。

    2026-11-16 实测：给 `weapon_list` 塞一个游戏里不存在的武器 id（如 10001）会让客户端
    `MoleMole.WeaponDataItem..ctor(uid, weaponID)` 抛 NullReferenceException，
    栈顶是 `StorageModule.OnGetEquipmentDataRsp` —— 之后整个大厅流程就停住了（黑屏）。
    参考实现 server-v2 的存档里 `Equipments.Data` 是空的（Weapon/Stigmata 列表为空），
    客户端照样能进大厅，所以这里只保留材料（Scoin 用），武器/圣痕列表留空。
    """
    material = encode_message({1: 100, 2: 100000})
    return encode_message({1: 0, 4: material, 5: True, 7: 0})


def _build_stage_data(cfg: "GatewayConfig" | None = None) -> bytes:
    """server-v2 语义：is_all=true + 全部关卡 is_done=1 / progress=max_progress / enter_times=1。

    客户端靠这份数据判断「序章、1-1 已通关」，因此不再播放/重走新手战斗流程。
    没有关卡表时退回单关（1-1）的最小形态，仅用于单元测试。
    """
    # 始终用全表（12770 条，is_done=1）：
    # 以前这里优先读 cfg.state.stages()，而 sqlite 的 stages 表是空的（存档里也没有 Stages 表），
    # 于是每次登录都下发 0 条关卡 → 客户端认为一关没打 → 弹新手教程、各系统标"新"。
    # 与 GetFinishGuideDataReq 是同一类坑：空表把全表兜底顶掉了。
    stages = _stage_payloads(cfg)
    if not stages:
        stage = encode_message({1: 10101, 2: 100, 3: 1, 11: 100, 16: True})
        return encode_message({1: 0, 2: stage, 5: True})
    return encode_message({1: 0, 2: stages, 5: True})


_STAGE_CACHE_KEY = ""
_STAGE_CACHE_PAYLOAD: bytes = b""
_STAGE_TABLE: dict[int, int] = {}
_STAGE_TABLE_KEY = ""
_STAGE_RULES = json.loads(Path(__file__).with_name('stage_rules.json').read_text(encoding='utf-8'))


def _stage_table(path: Path | None) -> dict[int, int]:
    """读 stage70.json（levelId -> maxProgress），按 mtime 缓存。"""
    global _STAGE_TABLE, _STAGE_TABLE_KEY
    if path is None:
        # 默认用包内 stage70.json（12770 条 levelId->maxProgress）；
        # 之前 None 直接返回空表，导致 GetStageDataRsp 只回 1 个关卡。
        path = Path(__file__).with_name("stage70.json")
    if not Path(path).is_file():
        return {}
    key = f"{path}:{Path(path).stat().st_mtime_ns}"
    if key == _STAGE_TABLE_KEY:
        return _STAGE_TABLE
    raw = json.loads(Path(path).read_text(encoding="utf-8"))
    _STAGE_TABLE = {int(k): int(v) for k, v in raw.items()}
    _STAGE_TABLE_KEY = key
    return _STAGE_TABLE


def _stage_payloads(cfg: "GatewayConfig" | None) -> list[bytes]:
    """把关卡表编成 Stage 消息列表（结果缓存，避免每次请求重编 1.2 万条）。"""
    global _STAGE_CACHE_KEY, _STAGE_CACHE_PAYLOAD
    if cfg is None:
        return []
    table = _stage_table(cfg.stage_table)
    if not table:
        return []
    key = _STAGE_TABLE_KEY
    if key == _STAGE_CACHE_KEY and _STAGE_CACHE_PAYLOAD:
        return _STAGE_CACHE_PAYLOAD  # type: ignore[return-value]
    payloads = [
        encode_message({1: sid, 2: prog, 3: 1, 16: True})
        for sid, prog in sorted(table.items())
    ]
    _STAGE_CACHE_KEY, _STAGE_CACHE_PAYLOAD = key, payloads  # type: ignore[assignment]
    return payloads


def _build_stage_chapters() -> bytes:
    """主线章节列表。

    以前只发 {chapter_id, has_take_challenge}，**没发 enter_player_level（字段 3）**，
    客户端把它当 0 处理 → 除第一章外全部判为「未解锁」，表现就是「只能进第一章」。
    现在按玩家等级下发（字段 3 = 可进入等级门槛），1 级即全部可进。
    """
    chapters = [encode_message({1: cid, 2: 0, 3: 1}) for cid in range(1, 38)]
    return encode_message({1: 0, 2: chapters})


# 主线章节「目录」用的固定包（对齐 server-v2 ChapterGroupGetDataReqHandler）。
# 我们原来只发了 1 个分组（章节 1、2），所以目录里只有第一章能进；
# PC 这个包有 13 个分组、覆盖章节 1~37，逐字节照抄（客户端对条目数/字段敏感，别改）。
CHAPTER_GROUP_BLOB = bytes.fromhex(
    "08001212080112060801100118031206080210021803122208021206080310031803120608041004180312060805100518031206080610061803122a08031206080710071803120608081008180312060809100918031206080a100a18031206080b100b1803122208041206080c100c18031206080d100d18031206080e100e18031206080f100f18031212080512060810101018031206081110111803121a08061206081210121803120608131013180312060814101418031212080712060815101518031206081610161803121a0808120608171017180312060818101818031206081910191803121a08091206081a101a18031206081b101b18031206081c101c18031212080a1206081d101d18031206081e101e1802120a080b1206081f101f1802121a080c1206082010201803120608211021180312060822102218021212080d120608241024180312060825102518021801"
)


def _build_chapter_group(body: bytes) -> bytes:
    return CHAPTER_GROUP_BLOB


def _build_player_card(cfg: "GatewayConfig | None" = None) -> bytes:
    """对齐 server-v2 GetPlayerCardReqHandler，并补上它漏掉的 `msg_data`。

    字段编号以 server-v2 Common.Resources.Proto\\GetPlayerCardRsp.cs 为准：
      1 retcode / 2 type(PlayerCardType, CARD_ALL=0) / 3 avatar_id_list / 4 medal_id_list
      5 msg_config(u32) / 6 msg_data(PlayerCardMsgData) / 10 elf_id_list / 12 medal_list

    2026-11-16 实测（logcat-run4 05:26:10）：只要回包到达，
    客户端 `MoleMole.PlayerModule.OnGetPlayerCardRsp` 必抛 NullReferenceException（×3，每次登录一次）。
    整个 GetPlayerCardRsp 里**唯一可以变成 null 的对象型字段就是 msg_data**（medal_list 解析后必是 List），
    参考实现也没下发它，所以 NRE 一直存在。这里补一个空的 PlayerCardMsgData 子消息
    （msg_index=0 / msg_config=0 / msg_list 空），让客户端反序列化时真的把对象建出来 ——
    属「补缺失数据让客户端自己的流程跑通」，不改任何客户端逻辑。
    """
    # 名片上展示的勋章：第一格放当前佩戴的勋章（与 GetMedalDataRsp / 主数据 field 43 同源）
    worn = cfg.state.on_medal_id() if (cfg is not None and cfg.state is not None) else 0
    medals = [encode_message({1: worn, 2: 0, 3: 0})] if worn else []
    medals = medals + [encode_message({1: 0, 2: 0, 3: 0}), encode_message({1: 0, 2: 0, 3: 0})]
    msg_data = encode_message({1: 0, 2: 0})
    return encode_message(
        {
            1: 0,
            2: 0,
            3: packed_u32([0, 0, 0]),
            4: packed_u32([worn]) if worn else None,
            6: msg_data,
            10: packed_u32([0]),
            12: medals,
        }
    )


def _build_stage_begin_rsp(body: bytes) -> bytes:
    """StageBeginReq(43) -> StageBeginRsp(44)，与 server-v2 StageBeginReqHandler.cs 同形。

    参考实现：retcode=Succ、stage_id 原样回、progress=0、is_collect_cheat_data=false。
    回包是客户端 `GameEntryPageContext.DoBeginLevel(rsp)` 唯一的触发源，
    缺它 → 序章 CG 播完后无限等（黑屏，且不再发任何请求）。
    """
    req = decode_fields(body)
    stage_id = _first_uint(req, 1, 0)
    return encode_message(
        {
            1: 0,          # retcode SUCC
            2: stage_id,   # stage_id
            3: 0,          # progress
            5: False,      # is_collect_cheat_data
        }
    )


def _build_stage_end_rsp(body: bytes) -> bytes:
    """StageEndReq(45) -> StageEndRsp(46)。

    StageEndReq 只有一个字节型 `body`（field 1，内嵌 StageEndReqBody），
    StageEndRsp 需要 stage_id(=2) 与 end_status(=22) 回显。
    这里只做「原样回执 + Succ」，不结算掉落/经验（参考实现的掉落结算依赖 Excel，
    本离线网关无此数据）；参数缺失时按 0 回，客户端只会刷新一次主界面数据。
    """
    stage_id = 0
    end_status = 0
    req = decode_fields(body)
    inner = req.get(1)
    if inner and isinstance(inner[0], bytes):
        try:
            inner_fields = decode_fields(inner[0])
        except ValueError:
            inner_fields = {}
        # StageEndReqBody: 1 stage_id / 2 end_status（server-v2 同名 .cs 为准）
        stage_id = _first_uint(inner_fields, 1, 0)
        end_status = _first_uint(inner_fields, 2, 0)
    return encode_message({1: 0, 2: stage_id, 22: end_status})


# Uniform table of simple Lobby acknowledgement replies:
#   req_cmd -> (rsp_cmd, fields_dict)
# 勋章消息体：限时勋章带 end_time（now+999 天），永久勋章 end_time=0 不写字段。
# 客户端会把「end_time 已过」的勋章画成灰的，所以限时勋章必须给一个未来的时间。
_MEDAL_MSGS = [encode_message({1: m, 2: _WIKI70.medal_end_time(m) or None})
               for m in _WIKI70.MEDAL_REPLY_IDS]

SIMPLE_LOBBY_ACKS: dict[int, tuple[int, dict[int, object]]] = {
    CMD["GetFriendListReq"]: (CMD["GetFriendListRsp"], {1: 0, 3: True}),
    CMD["GetRecommendFriendListReq"]: (CMD["GetRecommendFriendListRsp"], {1: 0}),
    CMD["GetHasGotItemIdListReq"]: (CMD["GetHasGotItemIdListRsp"], {1: 0}),
    CMD["GetBulletinReq"]: (CMD["GetBulletinRsp"], {1: 0, 3: True}),
    CMD["GetGobackReq"]: (CMD["GetGobackRsp"], {1: 0}),
    CMD["ReportClientDataVersionReq"]: (CMD["ReportClientDataVersionRsp"], {1: 0}),
    # 收藏 → 勋章：原来只回 {retcode:0, is_all:true}，medal_list 为空 → 一栏 0%。
    # 发 101001–105000 整段（客户端只认自己配置里的 id，多余静默忽略），
    # 限时勋章带 end_time，否则客户端会画成过期变灰。
    CMD["GetMedalDataReq"]: (CMD["GetMedalDataRsp"], {1: 0, 3: True, 2: _MEDAL_MSGS}),
    CMD["GetPediaReq"]: (CMD["GetPediaRsp"], {1: 0}),
    CMD["GetBuffEffectReq"]: (CMD["GetBuffEffectRsp"], {1: 0}),
    CMD["GetTrialAvatarReq"]: (CMD["GetTrialAvatarRsp"], {1: 0, 3: True}),
    CMD["GetAvatarRollDataReq"]: (CMD["GetAvatarRollDataRsp"], {1: 0}),
    CMD["GetPhotoDataReq"]: (CMD["GetPhotoDataRsp"], {1: 0}),
    CMD["LoginWishGetMainDataReq"]: (CMD["LoginWishGetMainDataRsp"], {1: 0}),
    CMD["ClientCheckNetworkEnvReq"]: (CMD["ClientCheckNetworkEnvRsp"], {1: 0}),
    CMD["GetActivityMainDataReq"]: (CMD["GetActivityMainDataRsp"], {1: 0}),
    CMD["GetRpgTaleReq"]: (CMD["GetRpgTaleRsp"], {1: 0, 12: True}),
    CMD["GetArmadaDataReq"]: (CMD["GetArmadaDataRsp"], {1: 0}),
    CMD["GetArmadaActivityListReq"]: (CMD["GetArmadaActivityListRsp"], {1: 0}),
    CMD["ClientReportReq"]: (CMD["ClientReportRsp"], {1: 0}),
    CMD["ClientReportBinReq"]: (CMD["ClientReportBinRsp"], {1: 0}),
    CMD["FinishPlotReq"]: (CMD["FinishPlotRsp"], {1: 0}),
    # Remaining social/MP/tail Reqs: return empty Succ Rsp so misclicks never hang spinning
    **{
        CMD[r]: (CMD[r[:-3] + "Rsp"], {1: 0})
        for r in (
            "CheckDormLikesDropReq", "CreateArmadaReq", "CreateLobbyReq", "DLCAvatarReviveReq",
            "ElfFragmentTransformReq", "ElfTakeCompensationReq", "ElfUpgradeLevelPeriodReq",
            "EnterWorldChatroomReq", "FinishOpenworldEndlessInvasionMonsterReq", "GetArmadaStageScoreActivityReq",
            "GetDormSnsDataReq", "GetDormVoteDataReq", "GetOpenworldEndlessPlayerWarInfoReq",
            "GetOpenworldEndlessStageInnerDataReq", "GetOpenworldEndlessTopGroupReq", "GetOtherDormDataReq",
            "GetOtherPlayerCardDataReq", "GetOtherPlayerClientSettingReq", "GetPrivateHistoryChatMsgReq",
            "GetProductListReq", "GetCardProductInfoReq", "GetProductRecommendListReq",
            "GetContinuousRechargeActivityReq", "GetVipRewardDataReq", "GetPrivilegeInfoReq",
            "GetWebActivityInfoReq", "GetScratchTicketReq", "GetCurrencyExchangeInfoReq",
            "GetSecurityPasswordReq", "GetAdventureStorySweepInfoReq", "GreedyEndlessTakeRankRewardReq",
            "GetRecommendArmadaReq", "GetTeamBriefInfoReq", "GetTeamListReq", "GetTeamStatusReq",
            "LikeDormReq", "MpGetMatchInfoReq", "MpMemberSetClientStatusReq", "MpTeamEnterLobbyReq",
            "OpenOpenworldQuestReq", "OpenworldEndlessChangeAvatarReq", "RefreshDLCTalentAffixReq",
            "ReportOpenworldEndlessDataReq", "SearchArmadaReq", "SelectDLCTalentAffixReq", "SetDormSnsInfoReq",
            "SetOpenworldEndlessMonsterGroupProgressReq", "StageInnerDataReportReq", "SwitchDLCAvatarTalentReq",
            "TakeDormLikesDropReq", "TriggerOpenworldEndlessTrapReq", "UseOpenworldEndlessItemReq",
        )
    },
}


def handle_packet(cfg: GatewayConfig, cmd_id: int, body: bytes) -> list[tuple[int, bytes]]:
    """Produce outgoing (rsp_cmd_id, rsp_body) pairs for an incoming 7.0 request."""
    now = int(time.time())

    if cmd_id == CMD["KeepAliveNotify"]:
        return []

    if cmd_id == CMD["GetPlayerTokenReq"]:
        req = decode_fields(body)
        acc_type = _first_uint(req, 1, 1)
        acc_uid = _first_str(req, 2, str(cfg.uid)) or str(cfg.uid)
        return [
            (
                CMD["GetPlayerTokenRsp"],
                encode_message(
                    {
                        1: 0,
                        2: cfg.uid,
                        3: cfg.token,
                        4: acc_type,
                        5: acc_uid,
                        18: 0,
                        19: 0,
                        22: 4,
                        26: acc_uid,
                    }
                ),
            )
        ]

    if cmd_id == CMD["PlayerLoginReq"]:
        req = decode_fields(body)
        acc_type = _first_uint(req, 11, 1)
        acc_uid = _first_str(req, 12, str(cfg.uid)) or str(cfg.uid)
        login_rsp = encode_message(
            {
                1: 0,
                4: bool(cfg.is_first_login),
                6: cfg.region_name,
                9: int(cfg.cg_type),
                11: 248,
                13: acc_type,
                14: acc_uid,
                15: 1,
                16: 0,
            }
        )
        mp_rsp = encode_message({1: 0, 2: 2, 3: 1, 9: 0})
        # 批 2：对齐 server-v2 的登录伴随下推（SwitchDataNotify + 家园 Sanctuary）
        return (
            [(CMD["PlayerLoginRsp"], login_rsp), (CMD["GetMpDataRsp"], mp_rsp)]
            + login_pushes(cfg)
        )

    if cmd_id == CMD["GetMainDataReq"]:
        from .sanctuary70 import main_info_rsp, start_notify
        return [(CMD["GetMainDataRsp"], _build_main_data(cfg, now)),
                (CMD["SanctuaryStartNotify"], start_notify()),
                (CMD["SanctuaryGetMainInfoRsp"], main_info_rsp(cfg))]

    if cmd_id == CMD["GetConfigReq"]:
        # 批 2：对齐 server-v2 —— 直接复用其 GetConfigReqHandler 内嵌的配置 blob
        # 保留未修改的原始字段，同时对齐活动文本并更新服务器时间、区名及次日时间。
        # 以前这里是 7 个字段的假桩，导致活动面板与商店初始化字符显示异常。
        from .config70 import build_config_rsp

        return [(CMD["GetConfigRsp"], build_config_rsp(cfg.region_name, int(now)))]

    if cmd_id == CMD["GetAvatarDataReq"]:
        # 批 3：全量存档（88 角色）优先，缺存档时退回 101-only 最小桩
        if _SAVE70.available:
            return [(CMD["GetAvatarDataRsp"], avatar_data_rsp(cfg.state))]
        return [(CMD["GetAvatarDataRsp"], _build_avatar_data())]

    if cmd_id == CMD["GetAvatarRollDataReq"]:
        # 与 server-v2 一样使用 Dorms.UnlockAvatarLists，而非空确认。
        from .protobuf import pack
        dorms = _SAVE70.table("Dorms")
        ids = (dorms[0].get("UnlockAvatarLists") or []) if dorms else []
        return [(CMD["GetAvatarRollDataRsp"], pack("GetAvatarRollDataRsp", {
            "retcode": 0, "is_all": True,
            "roll_list": [{"avatar_id": int(i), "progress": 1, "is_unlock": True} for i in ids],
        }))]

    if cmd_id == CMD["GetEquipmentDataReq"]:
        # 批 3：全量装备（1277 武器 / 1310 圣痕 / 12 材料），带引用完整性过滤
        if _SAVE70.available:
            return [(CMD["GetEquipmentDataRsp"], equipment_data_rsp(cfg.state))]
        return [(CMD["GetEquipmentDataRsp"], _build_equipment_data())]

    if cmd_id == CMD["GetStageDataReq"]:
        return [(CMD["GetStageDataRsp"], _build_stage_data(cfg))]

    # 进关链路（run4 实测的唯一死等点）：43 必须回 44，45 兜底回 46。
    # 即便 cg_type 已经修正成 CG_SEVEN_CHAPTER（不再自动进序章），
    # 主线/副本一旦点开还是会走这两个包，缺任何一个都会让客户端停在加载。
    if cmd_id == CMD["StageBeginReq"]:
        if cfg.state is not None:
            from .protobuf import unpack
            req = unpack('StageBeginReq', body)
            stage_id = int(req.get('stage_id') or 0)
            table = _stage_table(cfg.stage_table)
            if not stage_id or (table and stage_id not in table):
                return [(CMD['StageBeginRsp'], encode_message({1: 2, 2: stage_id}))]
            rule = _STAGE_RULES.get(str(stage_id))
            if rule is None:
                return [(CMD['StageBeginRsp'], encode_message({1: 2, 2: stage_id}))]
            retcode = cfg.state.begin_stage(stage_id, rule[0], req.get('avatar_id_list') or [],
                                            now, rule[5], rule[6])
            if retcode:
                return [(CMD['StageBeginRsp'], encode_message({1: retcode, 2: stage_id}))]
            return [(CMD['StageBeginRsp'], _build_stage_begin_rsp(body))]
        return [(CMD["StageBeginRsp"], _build_stage_begin_rsp(body))]

    if cmd_id == CMD["StageEndReq"]:
        if cfg.state is not None:
            from .protobuf import pack, unpack
            outer = unpack('StageEndReq', body)
            req = unpack('StageEndReqBody', outer.get('body', b''))
            stage_id = int(req.get('stage_id') or 0)
            status = int(req.get('end_status', 1))
            table = _stage_table(cfg.stage_table)
            rule = _STAGE_RULES.get(str(stage_id))
            challenges = sorted(set(int(i) for i in (req.get('challenge_index_list') or [])))
            drops = req.get('drop_item_list') or []
            awarded = None
            # Equipment/avatar grants need their own persistent model; never store them as materials.
            supported_drops = not any(d.get('is_equip_drop') or d.get('is_avatar_drop') for d in drops)
            if rule and status in (1, 2, 3, 4) and (status != 1 or supported_drops):
                awarded = cfg.state.end_stage(stage_id, status, int(table.get(stage_id, 1)), challenges,
                    drops, int(req.get('scoin_reward') or 0), int(req.get('avatar_exp_reward') or 0), rule, now)
            if awarded is None:
                return [(CMD['StageEndRsp'], pack('StageEndRsp', {
                    'retcode': 3 if status == 1 and not supported_drops else 2,
                    'stage_id': stage_id, 'end_status': status}) )]
            rsp = {'retcode': 0, 'stage_id': stage_id, 'end_status': status}
            pushes = []
            if status == 1:
                rsp.update({'player_exp_reward': awarded['player_exp_reward'],
                            'avatar_exp_reward': awarded['avatar_exp_reward'],
                            'scoin_reward': awarded['scoin_reward'],
                            'is_first_win': awarded['is_first_win'],
                            'progress': awarded['progress'],
                            'challenge_list': awarded['challenges']})
                pushes = [(CMD['GetMainDataRsp'], _build_main_data(cfg, now)),
                          (CMD['GetAvatarDataRsp'], avatar_data_rsp(cfg.state)),
                          (CMD['GetEquipmentDataRsp'], equipment_data_rsp(cfg.state)),
                          (CMD['GetWorldMapDataRsp'], WORLD_MAP_BLOB),
                          (CMD['GetStageDataRsp'], _build_stage_data(cfg))]
            return pushes + [(CMD['StageEndRsp'], pack('StageEndRsp', rsp))]
        return [(CMD["StageEndRsp"], _build_stage_end_rsp(body))]

    if cmd_id == CMD["GetMissionDataReq"]:
        from .mission70 import build_mission_data_rsp
        return [(CMD["GetMissionDataRsp"], build_mission_data_rsp(cfg.state))]

    if cmd_id == CMD["GetMissionRewardReq"]:
        from .mission70 import handle_get_mission_reward
        return handle_get_mission_reward(cfg, body, lambda: _build_main_data(cfg, now))

    from .growth70 import handle_growth_packet
    growth_replies = handle_growth_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if growth_replies is not None:
        return growth_replies

    from .block2_70 import handle_block2_packet
    block2_replies = handle_block2_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if block2_replies is not None:
        return block2_replies

    from .gacha70 import handle_gacha_packet
    gacha_replies = handle_gacha_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if gacha_replies is not None:
        return gacha_replies

    from .block4_70 import handle_block4_packet
    block4_replies = handle_block4_packet(cfg, cmd_id, body)
    if block4_replies is not None:
        return block4_replies

    from .block5_70 import handle_block5_packet
    block5_replies = handle_block5_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if block5_replies is not None:
        return block5_replies

    from .block6_70 import handle_block6_packet
    block6_replies = handle_block6_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if block6_replies is not None:
        return block6_replies

    from .block7_70 import handle_block7_packet
    block7_replies = handle_block7_packet(cfg, cmd_id, body)
    if block7_replies is not None:
        return block7_replies

    from .block8_70 import handle_block8_packet
    block8_replies = handle_block8_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if block8_replies is not None:
        return block8_replies

    from .block9_70 import handle_block9_packet
    block9_replies = handle_block9_packet(cfg, cmd_id, body)
    if block9_replies is not None:
        return block9_replies

    from .block10_70 import handle_block10_packet
    block10_replies = handle_block10_packet(cfg, cmd_id, body)
    if block10_replies is not None:
        return block10_replies

    from .block11_70 import handle_block11_packet
    block11_replies = handle_block11_packet(cfg, cmd_id, body, lambda: _build_main_data(cfg, now))
    if block11_replies is not None:
        return block11_replies

    if cmd_id == CMD["GetNewbieActivityReq"]:
        # 2026-12-04：之前回 {1:0,2:0,3:0}（retcode=SUCC + schedule 0），语义是
        # 「新手活动存在、只是 schedule 为 0」，客户端因此一直把本号当新手 →
        # 各系统反复弹新手引导，点掉重启又回来。
        # GetNewbieActivityRsp.Retcode 的枚举是 SUCC=0 / FAIL=1 / NOT_NEWBIE=2，
        # 正确表达「非新手」应回 NOT_NEWBIE(2)。参考实现 server-v2 干脆没有这个
        # handler（不回包），这里回显式枚举更干净。
        return [(CMD["GetNewbieActivityRsp"], encode_message({1: 2}))]

    if cmd_id == CMD["GetFinishGuideDataReq"]:
        # guide_id_list = **已解锁 CG 的 CgID 集合**（7.0 起 50001+），不是教程步骤 id。
        # 参考实现 server-v2/GetFinishGuideDataReqHandler.cs 恒回 40001-61000 整段；
        # 之前误用 finished_guides()（1500 段教程 id，库里 79 条）→ 客户端认为一个 CG 都没解锁
        # → 重播开场/序章、系统全标"新"、教程重弹。
        ids = list(range(GUIDE_ID_FROM, GUIDE_ID_TO + 1))
        if cfg.state is not None:
            # 库里若有超出区间的大 id（如 80001），一并带上
            ids += [i for i in cfg.state.finished_guides() if i > GUIDE_ID_TO]
        return [(CMD["GetFinishGuideDataRsp"], encode_message({1: 0, 2: packed_u32(ids)}))]

    if cmd_id == CMD["GetAvatarTeamDataReq"]:
        team = encode_message({1: 1, 2: packed_u32([101])})
        if _SAVE70.available:
            return [(CMD["GetAvatarTeamDataRsp"], team_data_rsp(cfg.state))]
        return [(CMD["GetAvatarTeamDataRsp"], encode_message({1: 0, 2: team}))]

    if cmd_id == CMD['UpdateAvatarTeamNotify']:
        if cfg.state is not None:
            from .protobuf import unpack
            team = unpack('UpdateAvatarTeamNotify', body).get('team')
            if team:
                cfg.state.set_avatar_team(int(team.get('stage_type') or 0), team.get('avatar_id_list') or [])
        return []

    if cmd_id == CMD["GetPlayerCardReq"]:
        return [(CMD["GetPlayerCardRsp"], _build_player_card(cfg))]

    if cmd_id == CMD["GetWarshipDataReq"]:
        # server-v2 GetWarshipDataReqHandler：is_all=true + 逐个 DefaultWarshipIds 组 WarshipThemeData。
        # 旧实现只回一条且写死 warship_id=400001（EVA 活动格纳库），既顶替了主界面，
        # 又让「舰桥选择」列表里只剩一个不可显示的隐藏主题。
        themes = [_warship_theme(cfg, wid) for wid in _warship_id_list(cfg)]
        return [(CMD["GetWarshipDataRsp"], encode_message({1: 0, 2: themes, 3: True}))]

    if cmd_id == CMD["GetWarshipItemDataReq"]:
        # 舰桥皮肤外观：以前只回 {retcode:0, is_all:true}（列表空）→ 外观页一件都没有。
        # 现在发 EntryThemeItemData.ThemeItemID 全量（19 个，400001..401999）。
        return [(CMD["GetWarshipItemDataRsp"], encode_message({
            1: 0, 3: True, 2: _WIKI70.WARSHIP_ITEM_IDS,
        }))]

    if cmd_id == CMD["GetWarshipTrialDataReq"]:
        # TrialWarship{sample_id=1, end_time=2}；server-v2 恒下发 SampleId=410002 / EndTime=now+400000。
        # 实测结论（docs\DEV-LOG.md [2026-11-16 16:0x]）：这一条只往舰桥列表塞试用项，
        # **不改变主界面加载的场景**；真正让主界面变成活动格纳库的是 warship_theme.warship_id。
        # 默认 trial_warship_id=0 即不下发；要复现/调出活动舰桥时用 --trial-warship-id 410002。
        if int(cfg.trial_warship_id) > 0:
            trial = encode_message({1: int(cfg.trial_warship_id), 2: now + 400000})
            return [(CMD["GetWarshipTrialDataRsp"], encode_message({1: 0, 2: trial, 3: True}))]
        return [(CMD["GetWarshipTrialDataRsp"], encode_message({1: 0, 3: True}))]

    if cmd_id == CMD["GetStageChapterReq"]:
        return [(CMD["GetStageChapterRsp"], _build_stage_chapters())]

    if cmd_id == CMD["ChapterGroupGetDataReq"]:
        return [(CMD["ChapterGroupGetDataRsp"], _build_chapter_group(body))]

    if cmd_id == CMD["GetWorldMapDataReq"]:
        return [(CMD["GetWorldMapDataRsp"], WORLD_MAP_BLOB)]

    if cmd_id == CMD["GetClientDataReq"]:
        req = decode_fields(body)
        want_type = _first_uint(req, 1, 0)
        want_id = _first_uint(req, 2, 0)
        blob = (cfg.state.get_client_data(want_type, want_id) if cfg.state is not None
                else CLIENT_DATA_ROWS.get((want_type, want_id)))
        if blob is None:
            # 与 server-v2 一致：库里没有就回 NOT_FOUND(2)，并原样带回 type/id
            return [
                (
                    CMD["GetClientDataRsp"],
                    encode_message({1: 2, 2: want_type, 3: want_id}),
                )
            ]
        # 命中：SUCC + client_data_list{ type, id, data }
        row = encode_message({1: want_type, 2: want_id, 3: blob})
        return [(CMD["GetClientDataRsp"], encode_message({1: 0, 2: want_type, 3: want_id, 4: row}))]

    if cmd_id == CMD["GetClientSettingReq"]:
        req = decode_fields(body)
        return [(CMD["GetClientSettingRsp"], encode_message({1: 0, 2: _first_uint(req, 1, 0), 3: False}))]

    if cmd_id == CMD["SyncTimeReq"]:
        req = decode_fields(body)
        return [(CMD["SyncTimeRsp"], encode_message({1: 0, 2: now, 3: _first_uint(req, 1, 0)}))]

    if cmd_id == CMD["GetAuthkeyReq"]:
        req = decode_fields(body)
        return [
            (
                CMD["GetAuthkeyRsp"],
                encode_message({1: 0, 2: "0", 3: _first_str(req, 1, ""), 4: 2, 5: 1}),
            )
        ]

    # 批 2：大厅核心系统（schema 驱动的回包，见 handlers_b2.py）
    b2 = B2_HANDLERS.get(cmd_id)
    if b2 is not None:
        return b2(cfg, body)

    simple = SIMPLE_LOBBY_ACKS.get(cmd_id)
    if simple is not None:
        rsp_cmd, fields = simple
        return [(rsp_cmd, encode_message(fields))]

    return []


class _GatewayServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, server_address: tuple[str, int], cfg: GatewayConfig):
        self.cfg = cfg
        self.log_lock = threading.Lock()
        self.session_lock = threading.Lock()
        self.sessions = {}
        self.session_senders = {}
        super().__init__(server_address, _GatewayHandler)

    def list_gm_sessions(self):
        with self.session_lock:
            return list(self.sessions.values())

    def push_gm(self, names):
        """Send native data responses to logged-in sessions without holding the registry lock."""
        with self.session_lock:
            targets = list(self.session_senders.items())
        if not targets:
            return {'sessions': 0, 'packets': [], 'errors': []}
        request_names = {'main': 'GetMainDataReq', 'avatar': 'GetAvatarDataReq',
                         'equipment': 'GetEquipmentDataReq', 'warship': 'GetWarshipDataReq',
                         'elf': 'GetElfDataReq', 'stage': 'GetStageDataReq'}
        packets = []
        for name in dict.fromkeys(names):
            if name in request_names:
                packets.extend(handle_packet(self.cfg, CMD[request_names[name]], b''))
        sent, errors = 0, []
        for key, sender in targets:
            try:
                for cmd, body in packets:
                    sender(cmd, body)
                sent += 1
            except OSError as exc:
                errors.append({'session': key, 'error': str(exc)})
        return {'sessions': sent, 'packets': [CMD_NAME.get(cmd, str(cmd)) for cmd, _ in packets],
                'errors': errors}


class _GatewayHandler(socketserver.BaseRequestHandler):
    def _record(self, direction: str, cmd_id: int, body: bytes, uid: int = 0) -> None:
        srv: _GatewayServer = self.server  # type: ignore[assignment]
        name = CMD_NAME.get(cmd_id, f"Unknown_{cmd_id}")
        row = {
            "time": time.time(),
            "direction": direction,
            "cmd": cmd_id,
            "name": name,
            "len": len(body),
            "uid": uid,
            "body": body[:256].hex(),
        }
        if cmd_id != CMD["KeepAliveNotify"]:
            print(f"[TCP:{direction}] {name} ({cmd_id}) len={len(body)}", flush=True)
        if srv.cfg.log_path is not None:
            srv.cfg.log_path.parent.mkdir(parents=True, exist_ok=True)
            with srv.log_lock, srv.cfg.log_path.open("a", encoding="utf-8") as fh:
                fh.write(json.dumps(row) + "\n")

    def handle(self) -> None:
        srv: _GatewayServer = self.server  # type: ignore[assignment]
        cfg = srv.cfg
        sock: socket.socket = self.request
        sock.settimeout(1.0)
        send_lock = threading.Lock()
        stop_event = threading.Event()

        # 连接级日志：区分「根本没连上」与「连上但没发帧」
        peer = self.client_address
        t0 = time.time()
        first_frame = threading.Event()

        def conn_log(msg: str) -> None:
            print(f"[TCP] {peer[0]}:{peer[1]} {msg} (+{time.time() - t0:.1f}s)", flush=True)

        conn_log("connected")

        def first_frame_watchdog() -> None:
            if not first_frame.wait(cfg.first_frame_timeout):
                conn_log(f"WARN 首帧超时 {cfg.first_frame_timeout:.0f}s：连接已建立但未收到任何 7.0 帧"
                         "（客户端此时通常卡在 SDK 初始化回调）")

        threading.Thread(target=first_frame_watchdog, daemon=True).start()

        def send_frame(cmd_id: int, body: bytes) -> None:
            raw = pack_frame(cmd_id, body,
                             uid=cfg.uid if cfg.send_uid_in_header else 0)
            with send_lock:
                # Raise send timeout during burst responses (e.g. 166KB GetStageDataRsp)
                # so the server does not disconnect while Unity loads the 3D Bridge scene.
                prev_to = sock.gettimeout()
                sock.settimeout(60.0)
                try:
                    sock.sendall(raw)
                finally:
                    sock.settimeout(prev_to)
            self._record("out", cmd_id, body)

        def keepalive_loop() -> None:
            while not stop_event.wait(cfg.keepalive_interval):
                try:
                    send_frame(CMD["KeepAliveNotify"], b"")
                except OSError as exc:
                    conn_log(f"keepalive send error: {exc!r}")
                    break

        ka_thread = threading.Thread(target=keepalive_loop, daemon=True)
        ka_thread.start()

        buf = bytearray()
        try:
            while not stop_event.is_set():
                try:
                    chunk = sock.recv(65536)
                except (socket.timeout, BlockingIOError):
                    continue
                except OSError as exc:
                    conn_log(f"recv error: {exc!r}")
                    break
                if not chunk:
                    break
                buf.extend(chunk)
                for frame_uid, cmd_id, body in extract_frames(buf):
                    if not first_frame.is_set():
                        first_frame.set()
                        conn_log("首帧已到")
                    self._record("in", cmd_id, body, uid=frame_uid)
                    replies = handle_packet(cfg, cmd_id, body)
                    if not replies and cmd_id not in (CMD["KeepAliveNotify"], CMD["UpdateAvatarTeamNotify"]):
                        print(f"[TCP:UNHANDLED] cmd={cmd_id} ({CMD_NAME.get(cmd_id, '?')})", flush=True)
                    for rsp_cmd, rsp_body in replies:
                        send_frame(rsp_cmd, rsp_body)
                    if cmd_id == CMD["PlayerLoginReq"]:
                        key = f"{peer[0]}:{peer[1]}"
                        with srv.session_lock:
                            srv.sessions[key] = {'id': key, 'sessionId': key, 'uid': cfg.uid}
                            srv.session_senders[key] = send_frame
        finally:
            with srv.session_lock:
                srv.sessions.pop(f"{peer[0]}:{peer[1]}", None)
                srv.session_senders.pop(f"{peer[0]}:{peer[1]}", None)
            stop_event.set()
            first_frame.set()
            conn_log("disconnected")
            ka_thread.join(timeout=1.0)


def create_gateway_server(cfg: GatewayConfig, bind_host: str = "0.0.0.0") -> socketserver.TCPServer:
    """Create the 7.0 TCP Gateway server bound to (bind_host, cfg.port)."""
    return _GatewayServer((bind_host, cfg.port), cfg)



