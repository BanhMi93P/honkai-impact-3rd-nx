"""Block 7 handlers: Openworld, Elf, and ScDLC (APHO 2)."""

from __future__ import annotations

import json
import random
import time
from pathlib import Path

from .cmdid70 import CMD_FULL as CMD
from .proto70 import encode_message
from .protobuf import pack, unpack
from .save70 import SAVE

_DIR = Path(__file__).resolve().parent
BLOCK7_CATALOG: dict = json.loads((_DIR / "block7_catalog.json").read_text(encoding="utf-8"))

# 开放世界委托池（questType==1 且非活动委托），由 data/ow_quests.json 提供：[questId, rarity]
try:
    _OWQ_FILE: dict = json.loads((_DIR / "data" / "ow_quests.json").read_text(encoding="utf-8"))
    _OWQ: dict = _OWQ_FILE.get("maps") or {}
    _SAKURA_TECH: dict = _OWQ_FILE.get("sakura_tech") or {}
except Exception:
    _OWQ, _SAKURA_TECH = {}, {}


def _ow_quest_list(map_id: int, n: int = 5) -> list[dict]:
    """按 rarity 权重确定性抽 n 条委托。

    权重 = max(1, 16 - rarity)（稀有度越低越常见，对齐 PC 的 OwQuestService.Weight）。
    用 map_id 做种子，保证同一张图每次抽到的都一样，界面不会每次打开都变。

    为什么必须下发：客户端 OpenworldQuestData.quest_list 为空时，
    委托界面会一直转圈；而且 GetOpenworldMapRsp 内容过少会让「开放世界」
    页面被判成空、2 秒后自己退出（PC 源码注释里写死了这个现象）。
    """
    items = _OWQ.get(str(map_id)) or []
    if not items:
        return []
    rnd = random.Random("owq|%d" % map_id)
    pool = list(items)
    picks: list[list[int]] = []
    for _ in range(min(n, len(pool))):
        weights = [max(1, 16 - int(r)) for _, r in pool]
        x = rnd.randrange(sum(weights))
        acc = 0
        for i, w in enumerate(weights):
            acc += w
            if x < acc:
                picks.append(pool.pop(i))
                break
    return [{"id": int(q), "status": 1, "position": i + 1, "progress": 0,
             "rarity_reward_id": 0, "finish_challenge_list": []}
            for i, (q, _r) in enumerate(picks)]

_SHOW_MAPS = (1, 2, 111, 112, 113, 114, 301, 302, 303, 401, 501, 601, 701, 801, 901, 902, 903, 1001, 2001)


def _ow_spawn_point(map_id: int, base_sp: str) -> str:
    """拼 GetOpenworldMapRsp.spawn_point。

    **格式是 "出生点名:areaId"**，不是配置里的 "areaId:出生点名" —— 必须反写。
    客户端会按 `名称:数字` 解析，写成 `102:Door` 会抛
    `FormatException: Input string was not in a correct format`
    （栈顶 `NewOpenWorldModule.OnGetOpenworldMapRsp`），页面装配失败后直接退出。
    依据：PC `OwSpawnPoints` 注释「读 OpenWorldArea.switchPoint（"目标areaId:出生点名"），
    反写成 "出生点名:目标areaId"」。
    """
    out: list[str] = []
    seen: set[str] = set()

    def add(raw: str) -> None:
        raw = raw.strip()
        if not raw:
            return
        if ":" in raw:
            area, _, name = raw.partition(":")
            if area.strip().isdigit() and name.strip():
                raw = "%s:%s" % (name.strip(), area.strip())
        if raw not in seen:
            seen.add(raw)
            out.append(raw)

    for p in base_sp.split(","):
        add(p)
    for group in BLOCK7_CATALOG["ow_switch_points"].get(str(map_id), []):
        for p in str(group).split(","):
            add(p)
    return ",".join(out)


def _scdlc_defaults() -> dict[int, dict]:
    out: dict[int, dict] = {}
    for aid in BLOCK7_CATALOG["scdlc_avatars"]:
        tlist = BLOCK7_CATALOG["scdlc_talents"].get(str(aid), [])
        talents = [{"talent_id": int(t["id"]), "talent_level": 1} for t in tlist]
        equip = []
        for ttype in (2, 3, 4):
            first = next((int(t["id"]) for t in tlist if int(t["type"]) == ttype), 0)
            if first > 0:
                equip.append(first)
        out[int(aid)] = {"level": 90, "talents": talents, "equip_talents": equip}
    return out


def build_elf_data_rsp(state) -> bytes:
    """Build GetElfDataRsp(2101) with persisted elf_progress overrides."""
    elf_rows = SAVE.table("Elfs")
    e0 = elf_rows[0] if elf_rows else {}
    ov_map = state.elf_progress() if state is not None else {}
    elves = []
    for e in (e0.get("Elves") or []):
        eid = int(e.get("ElfId") or 0)
        ov = ov_map.get(eid)
        skills_map = {int(k): int(v) for k, v in ov["skills"].items()} if ov else {}
        skill_list = []
        for sk in (e.get("SkillLists") or []):
            sid = int(sk.get("SkillId") or 0)
            slv = skills_map.get(sid, int(sk.get("SkillLevel") or 1))
            skill_list.append({"skill_id": sid, "skill_level": slv})
        elves.append({
            "elf_id": eid,
            "level": ov["level"] if ov else int(e.get("Level") or 1),
            "exp": ov["exp"] if ov else int(e.get("Exp") or 0),
            "star": ov["star"] if ov else int(e.get("Star") or 1),
            "compensate_level": int(e.get("CompensateLevel") or 0),
            "total_compensate_exp": int(e.get("TotalCompensateExp") or 0),
            "equip_talent_id_list": [int(x) for x in (e.get("EquipTalentIdLists") or []) if x],
            "skill_list": skill_list,
        })
    if state is not None:
        existing = {item['elf_id'] for item in elves}
        catalog = json.loads(Path(__file__).with_name('gm_ownership_catalog.json').read_text(encoding='utf-8-sig'))
        for eid, star in state.gm_owned_elfs():
            if eid not in existing:
                ov = ov_map.get(eid)
                skills = [{'skill_id':int(s['ElfSkillID']), 'skill_level':int(s['MaxLv'])}
                          for s in catalog['skills'] if int(s['ElfID']) == eid]
                elves.append({'elf_id': eid, 'level': ov['level'] if ov else 80,
                              'exp': ov['exp'] if ov else 0, 'star': ov['star'] if ov else star,
                              'skill_list': skills})
    frags = [
        {"elf_id": int(f.get("ElfId") or 0), "fragment_num": int(f.get("FragmentNum") or 0)}
        for f in (e0.get("ElfFragments") or [])
    ]
    return pack("GetElfDataRsp", {
        "retcode": 0,
        "elf_list": elves,
        "elf_fragment_list": frags,
        "is_take_compensation": False,
    })


def handle_block7_packet(cfg, cmd_id: int, body: bytes) -> list[tuple[int, bytes]] | None:
    """Handle Block 7 CmdIDs; return None if cmd_id is not handled here."""
    state = cfg.state
    if state is None:
        return None
    now = int(time.time())

    # --- Openworld ---
    if cmd_id == CMD["GetNewOpenworldReq"]:
        ow_by_id = {int(x.get("MapId") or 0): x for x in SAVE.table("OpenWorlds")}
        map_ids = sorted(set(ow_by_id) | set(_SHOW_MAPS))
        map_list = []
        for mid in map_ids:
            cyc = int(BLOCK7_CATALOG["ow_cycles"].get(str(mid), int((ow_by_id.get(mid) or {}).get("Cycle") or 1)))
            map_list.append({
                "map_id": mid,
                "status": 2,  # AutoActivate（参考 openworld.json 的 map_status=2）
                "cycle": cyc,
                "quest_level": 30,
                "has_take_finish_reward_cycle": cyc,
            })
        return [(CMD["GetNewOpenworldRsp"], pack("GetNewOpenworldRsp", {
            "retcode": 0,
            "data_type": 0,
            "map_list": map_list,
            "next_refresh_time": now + 604800,
            "close_time": now + 604800,
            "global_random_seed": now & 0x7FFFFFFF,
            "tech": [{"map_id": m} for m in _SHOW_MAPS],
            "quest_level": 30,
            "quest_star": 141,
            "max_quest_level": 30,
        }))]

    if cmd_id == CMD["GetOpenworldMapReq"]:
        req = unpack("GetOpenworldMapReq", body)
        mid = int(req.get("map_id") or 1)
        ow_row = next((x for x in SAVE.table("OpenWorlds") if int(x.get("MapId") or 0) == mid), {})
        cyc = int(BLOCK7_CATALOG["ow_cycles"].get(str(mid), int(ow_row.get("Cycle") or 1)))
        sp = _ow_spawn_point(mid, str(ow_row.get("SpawnPoint") or ""))
        area_states = [
            {
                "area_id": aid,
                "entity_state_list": [{"entity_id": eid, "entity_state": st} for eid, st in ents],
            }
            for aid, ents in sorted(state.ow_entity_states(mid).items())
        ]
        return [(CMD["GetOpenworldMapRsp"], pack("GetOpenworldMapRsp", {
            "retcode": 0,
            "map_id": mid,
            "cycle": cyc,
            "event_random_seed": now & 0x7FFFFFFF,
            "spawn_point": sp,
            "status": 2,
            "quest_data": {
                "level": 30,
                "star": 141,
                "is_open": True,
                "max_quest_level": 30,
                "is_can_abandon": True,
                # 委托列表：以前这里是空的 → 页面被判成空、2 秒退出
                "quest_list": _ow_quest_list(mid),
            },
            # 科技数据：樱色轮回（map 2）要带等级/技能，其它图只给 map_id。
            # PC 的 SakuraServant.Snapshot 只在 map==2 且剧情全通时填，这里对齐。
            "tech_data": (dict(_SAKURA_TECH) if mid == int(_SAKURA_TECH.get("map_id") or -1)
                          else {"map_id": mid}),
            "has_take_finish_reward_cycle": cyc,
            "area_entity_state_list": area_states,
        }))]

    if cmd_id == CMD["GetOpenworldStoryReq"]:
        return [(CMD["GetOpenworldStoryRsp"], pack("GetOpenworldStoryRsp", {
            "retcode": 0,
            "finish_story_id_list": BLOCK7_CATALOG["ow_story_ids"],
            "is_all": True,
        }))]

    if cmd_id == CMD["OpenworldStageBeginReq"]:
        req = unpack("OpenworldStageBeginReq", body)
        return [(CMD["OpenworldStageBeginRsp"], pack("OpenworldStageBeginRsp", {
            "retcode": 0,
            "map_id": int(req.get("map_id") or 0),
        }))]

    if cmd_id == CMD["OpenworldStageEndReq"]:
        req = unpack("OpenworldStageEndReq", body)
        return [(CMD["OpenworldStageEndRsp"], pack("OpenworldStageEndRsp", {
            "retcode": 0,
            "end_status": int(req.get("end_status") or 0),
            "map_id": int(req.get("map_id") or 0),
        }))]

    if cmd_id == CMD["ReportOpenworldAreaEntityStateReq"]:
        req = unpack("ReportOpenworldAreaEntityStateReq", body)
        mid = int(req.get("map_id") or 0)
        if mid > 0:
            for area in (req.get("area_entity_state_list") or []):
                aid = int(area.get("area_id") or 0)
                ents = [
                    (int(e.get("entity_id") or 0), int(e.get("entity_state") or 0))
                    for e in (area.get("entity_state_list") or [])
                    if int(e.get("entity_id") or 0) > 0
                ]
                if aid > 0 and ents:
                    state.save_ow_entity_states(mid, aid, ents)
            if int(req.get("area_id") or 0) > 0 and int(req.get("entity_id") or 0) > 0:
                state.save_ow_entity_states(mid, int(req["area_id"]), [(int(req["entity_id"]), 2)])
        return [(CMD["ReportOpenworldAreaEntityStateRsp"], encode_message({1: 0}))]

    # --- Elf ---
    if cmd_id == CMD["GetElfDataReq"]:
        return [(CMD["GetElfDataRsp"], build_elf_data_rsp(state))]

    # --- ScDLC (APHO 2) ---
    if cmd_id == CMD["GetScDLCReq"]:
        prefs = state.profile_prefs()
        avatars = state.scdlc_avatars(_scdlc_defaults())
        return [(CMD["GetScDLCRsp"], pack("GetScDLCRsp", {
            "retcode": 0,
            "fever": {
                "level": 30,
                "exp": 0,
                "fever_slot_num": 0,
                "has_take_reward_level": 30,
                "active_suite_id": 0,
            },
            "avatar_list": [
                {
                    "avatar_id": a["avatar_id"],
                    "level": a["level"],
                    "talent_list": a["talents"],
                    "equip_talent_list": a["equip_talents"],
                }
                for a in avatars
            ],
            "daily_quest_data": {},
            "name": prefs["nickname"] or "开源免费",
            "max_challenge_reward_take_progress": 0,
            "max_active_fever_ability_group_num": 0,
        }))]

    return None
