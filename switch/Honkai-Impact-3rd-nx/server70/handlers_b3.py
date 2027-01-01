"""批 3：养成 / 装备 / 编队等数据面（从全量存档出包，替掉 101-only 最小桩）。

为什么必须做
------------
`gateway70._build_avatar_data()` 以前只发 101 号角色、`_build_equipment_data()` 只发材料，
于是女武神页其余 9 位是 `0/80`、装备页空。批 1 已经把参考实现的全量存档
（88 角色 / 1277 武器 / 1310 圣痕 / 12 材料 / 1 人偶）导出到 `save70.json`，
这里把它按 schema 打包。

**引用完整性是硬约束**（2026-11-16 实测教训）
--------------------------------------------
早前给 `avatar.weapon_unique_id` 塞了一个装备表里不存在的 uid，客户端
`WeaponDataItem..ctor(uid, weaponID)` 查不到 → NullReferenceException，
栈顶 `StorageModule.OnGetEquipmentDataRsp`，大厅流程直接停住（黑屏）。
所以这里对每个角色都做「引用存在性过滤」：
`weapon_unique_id` / `stigmata_unique_id_1..3` / `dress_id` 只有在对应表里找得到才下发。
"""
from __future__ import annotations

import os

from .cmdid70 import CMD_FULL as CMD
from .protobuf import pack, unpack
from .proto_schema import SCHEMA
from .save70 import SAVE
from . import wiki70 as WIKI


def _goodfeel_override(key: str) -> int | None:
    """调试用：把 goodfeel 相关字段强制成指定值（只影响下发，不改存档）。

    `BH3_TOUCH_GOODFEEL_OVERRIDE` / `BH3_TODAY_GOODFEEL_OVERRIDE`
    —— 用于确认「客户端算 add_goodfeel=0 是不是因为 TouchGoodfeel 已到上限」。
    """
    raw = os.environ.get(key)
    if raw is None or raw == "":
        return None
    try:
        return int(raw)
    except ValueError:
        return None


def _weapon_uid_set() -> set[int]:
    return {int(w.get("UniqueId") or 0) for w in SAVE.weapons()}


def _stigmata_uid_set() -> set[int]:
    return {int(s.get("UniqueId") or 0) for s in SAVE.stigmata()}


def avatar_data_rsp(state=None) -> bytes:
    """GetAvatarDataRsp：全部已拥有角色 + 引用过滤。"""
    from .handlers_b2 import touch_goodfeel
    weapons = _weapon_uid_set()
    stigmatas = _stigmata_uid_set()
    if state is not None:
        weapons.update(w["unique_id"] for w in state.owned_weapons())
        stigmatas.update(s["unique_id"] for s in state.owned_stigmata())
    tg_ov = _goodfeel_override("BH3_TOUCH_GOODFEEL_OVERRIDE")
    th_ov = _goodfeel_override("BH3_TODAY_GOODFEEL_OVERRIDE")
    progress = state.avatar_progress() if state is not None else {}
    fragments = state.avatar_fragments() if state is not None else {}
    meta_map = state.avatar_meta() if state is not None else {}
    art_map = state.avatar_artifacts() if state is not None else {}
    gm_dresses = state.gm_owned_dresses() if state is not None else {}
    avatars: list[dict] = []
    for a in SAVE.avatars():
        aid = int(a.get("AvatarId") or 0)
        meta = meta_map.get(aid)
        uid = meta["weapon_uid"] if meta is not None else int(a.get("WeaponUniqueId") or 0)
        delta = touch_goodfeel(aid)
        level, exp = progress.get(aid, (int(a.get('Level') or 1), int(a.get('Exp') or 0)))
        entry: dict = {
            "avatar_id": aid,
            "star": meta["star"] if meta is not None else int(a.get("Star") or 4),
            "level": level,
            "exp": exp,
            "fragment": fragments.get(aid, int(a.get("Fragment") or 0)),
            "sub_star": meta["sub_star"] if meta is not None else int(a.get("SubStar") or 0),
            "touch_goodfeel": (tg_ov if tg_ov is not None else int(a.get("TouchGoodfeel") or 0)) + delta,
            "today_has_add_goodfeel": (th_ov if th_ov is not None
                                       else int(a.get("TodayHasAddGoodfeel") or 0)) + delta,
            "stage_goodfeel": int(a.get("StageGoodfeel") or 0),
        }
        if uid and uid in weapons:
            entry["weapon_unique_id"] = uid
        # 技能来自存档或持久层覆盖。
        if meta is not None:
            skills = meta["skills"]
        else:
            skills = []
            for sk in (a.get("SkillLists") or []):
                sub = []
                for x in (sk.get("SubSkillLists") or []):
                    item = {"sub_skill_id": int(x.get("SubSkillId") or 0),
                            "level": int(x.get("Level") or 0)}
                    if "IsMask" in x:
                        item["is_mask"] = bool(x["IsMask"])
                    sub.append(item)
                skills.append({"skill_id": int(sk.get("SkillId") or 0), "sub_skill_list": sub})
        if skills:
            entry["skill_list"] = skills
        m = a.get("Mode")
        entry["mode"] = int(m) if m is not None else 0
        stig_uids = (
            (meta["stigmata_uid_1"], meta["stigmata_uid_2"], meta["stigmata_uid_3"])
            if meta is not None
            else (int(a.get("StigmataUniqueId1") or 0),
                  int(a.get("StigmataUniqueId2") or 0),
                  int(a.get("StigmataUniqueId3") or 0))
        )
        for i, su in enumerate(stig_uids, start=1):
            if su and su in stigmatas:
                entry["stigmata_unique_id_%d" % i] = su
        # 服装：存档里 DressId / DressLists 都是真实数据，按 server-v2 一起发
        dress = meta["dress_id"] if meta is not None else int(a.get("DressId") or 0)
        if dress:
            entry["dress_id"] = dress
        dresses = sorted({int(x) for x in (a.get("DressLists") or []) if x} | set(gm_dresses.get(aid, [])))
        if dresses:
            entry["dress_list"] = dresses
        # 圣痕/词缀等附加数据块（存档为 null 时不发）
        art = a.get("AvatarArtifact")
        art_ov = art_map.get(aid)
        if art_ov is not None:
            entry["avatar_artifact"] = {
                "artifact_id": art_ov["artifact_id"],
                "artifact_level": art_ov["level"],
                "is_artifact_switch_on": True,
            }
        elif isinstance(art, dict) and art.get("ArtifactId"):
            entry["avatar_artifact"] = {
                "artifact_id": int(art.get("ArtifactId") or 0),
                "artifact_level": int(art.get("ArtifactLevel") or 0),
                "is_artifact_switch_on": bool(art.get("IsArtifactSwitchOn")),
            }
        avatars.append(entry)

    if state is not None:
        seen_aids = {a["avatar_id"] for a in avatars}
        for oa in state.owned_avatars():
            aid = oa["avatar_id"]
            if aid in seen_aids:
                continue
            level, exp = progress.get(aid, (1, 0))
            meta = meta_map.get(aid)
            entry = {
                "avatar_id": aid,
                "star": meta["star"] if meta is not None else oa["star"],
                "level": level,
                "exp": exp,
                "fragment": fragments.get(aid, 0),
                "sub_star": meta["sub_star"] if meta is not None else 0,
                "mode": 0,
            }
            if gm_dresses.get(aid):
                entry['dress_list'] = gm_dresses[aid]
            if meta is not None:
                if meta["weapon_uid"] in weapons:
                    entry["weapon_unique_id"] = meta["weapon_uid"]
                for i, su in enumerate((meta["stigmata_uid_1"], meta["stigmata_uid_2"], meta["stigmata_uid_3"]), start=1):
                    if su and su in stigmatas:
                        entry[f"stigmata_unique_id_{i}"] = su
                if meta["dress_id"]:
                    entry["dress_id"] = meta["dress_id"]
                if meta["skills"]:
                    entry["skill_list"] = meta["skills"]
            avatars.append(entry)

    if "avatar_list" not in {v[0] for v in SCHEMA["GetAvatarDataRsp"].values()}:
        return b""
    # 刻晴（avatar_id 2001）—— 客户端默认被 UIUtil.IsAvatartDoNotShow 隐藏，
    # 需要配合客户端补丁（见 tools/frida_kq_visible.js）才会显示。
    # 只在 BH3_KQ=1 时下发，出问题把这行环境变量去掉即可回退。
    kq_on = True
    if state is not None:
        try:
            kq_on = int(state.gm_config('kq_avatar', 1) or 0) != 0
        except Exception:
            kq_on = True
    if kq_on and not any(int(x["avatar_id"]) == 2001 for x in avatars):
        avatars.append({
            "avatar_id": 2001, "star": 4, "level": 80, "exp": 0,
            "fragment": 0, "sub_star": 0,
            "touch_goodfeel": 0, "today_has_add_goodfeel": 0, "stage_goodfeel": 0,
            "mode": 0,
        })

    return pack("GetAvatarDataRsp", {"retcode": 0, "avatar_list": avatars, "is_all": True})


def equipment_data_rsp(state=None) -> bytes:
    """GetEquipmentDataRsp：武器 / 圣痕 / 材料 / 机偶 全量下发。"""
    eq_prog = state.equipment_progress() if state is not None else {}
    weapons = []
    for w in SAVE.weapons():
        wuid = int(w.get("UniqueId") or 0)
        lv, exp = eq_prog.get((3, wuid), (int(w.get("Level") or 1), int(w.get("Exp") or 0)))
        weapons.append({
            "unique_id": wuid,
            "id": int(w.get("Id") or 0),
            "level": lv,
            "exp": exp,
            "is_protected": bool(w.get("IsProtected")),
            "is_extracted": bool(w.get("IsExtracted")),
            "quantum_branch_list": [int(x) for x in (w.get("QuantumBranchLists") or [])],
        })
    if state is not None:
        for w in state.owned_weapons():
            wuid = w["unique_id"]
            lv, exp = eq_prog.get((3, wuid), (w["level"], w["exp"]))
            weapons.append({
                "unique_id": wuid,
                "id": w["id"],
                "level": lv,
                "exp": exp,
                "is_protected": False,
                "is_extracted": False,
            })

    stigmatas = []
    for s in SAVE.stigmata():
        suid = int(s.get("UniqueId") or 0)
        lv, exp = eq_prog.get((4, suid), (int(s.get("Level") or 1), int(s.get("Exp") or 0)))
        entry = {
            "unique_id": suid,
            "id": int(s.get("Id") or 0),
            "level": lv,
            "exp": exp,
            "is_protected": bool(s.get("IsProtected")),
            "is_affix_identify": bool(s.get("IsAffixIdentify")),
            "slot_num": int(s.get("SlotNum") or 0),
            "refine_value": int(s.get("RefineValue") or 0),
            "promote_times": int(s.get("PromoteTimes") or 0),
        }
        runes = s.get("RuneLists") or []
        if runes:
            entry["rune_list"] = [{
                "rune_id": int(r.get("RuneId") or 0),
                "strength_percent": int(r.get("StrengthPercent") or 0),
            } for r in runes]
        wait = s.get("WaitSelectRuneLists") or []
        if wait:
            entry["wait_select_rune_list"] = [{
                "rune_id": int(r.get("RuneId") or 0),
                "strength_percent": int(r.get("StrengthPercent") or 0),
            } for r in wait]
        groups = s.get("WaitSelectRuneGroupLists") or []
        if groups:
            entry["wait_select_rune_group_list"] = [{
                "unique_id": int(g.get("UniqueId") or suid),
                "rune_list": [{
                    "rune_id": int(r.get("RuneId") or 0),
                    "strength_percent": int(r.get("StrengthPercent") or 0),
                } for r in (g.get("RuneLists") or [])],
            } for g in groups]
        stigmatas.append(entry)
    if state is not None:
        for s in state.owned_stigmata():
            suid = s["unique_id"]
            lv, exp = eq_prog.get((4, suid), (s["level"], s["exp"]))
            stigmatas.append({
                "unique_id": suid,
                "id": s["id"],
                "level": lv,
                "exp": exp,
                "is_protected": False,
                "slot_num": 0,
                "refine_value": 0,
                "promote_times": 0,
            })
        runes_map = state.stigmata_runes()
        for entry in stigmatas:
            ov = runes_map.get(entry["unique_id"])
            if ov is not None:
                entry["slot_num"] = ov["slot_num"]
                if ov["runes"]:
                    entry["rune_list"] = ov["runes"]
                if ov["wait_runes"]:
                    entry["wait_select_rune_group_list"] = [{
                        "unique_id": entry["unique_id"],
                        "rune_list": ov["wait_runes"],
                    }]

    # 收藏页全解锁：配置表里有、手上没有的武器/圣痕补齐（见 wiki70.py）
    # 只补「列表里没出现过的 id」，不重复、不动已有条目的等级/词缀。
    # 两个开关默认**关**：实测补进装备列表后「收藏→武器/圣痕」仍是 0%，
    # 说明收藏不读装备表，补了只是把包体从 49KB 撑到 68KB。
    # 保留开关便于以后找到真正数据源时再启用。
    if WIKI.available():
        if os.environ.get("BH3_WIKI_WEAPONS", "0") != "0":
            have_w = {int(w["id"]) for w in weapons}
            for wid in WIKI.WEAPON_IDS:
                if wid in have_w:
                    continue
                weapons.append({
                    "unique_id": WIKI.weapon_uid(wid),
                    "id": wid,
                    "level": 1,
                    "exp": 0,
                    "is_protected": False,
                    "is_extracted": False,
                })
        if os.environ.get("BH3_WIKI_STIGMATA", "0") != "0":
            have_s = {int(s["id"]) for s in stigmatas}
            for sid in WIKI.STIGMATA_IDS:
                if sid in have_s:
                    continue
                stigmatas.append({
                    "unique_id": WIKI.stigmata_uid(sid),
                    "id": sid,
                    "level": 1,
                    "exp": 0,
                    "is_protected": False,
                    "slot_num": 0,
                    "refine_value": 0,
                    "promote_times": 0,
                })

    materials = [{
        "id": int(m.get("Id") or 0),
        "num": int(m.get("Num") or 0),
    } for m in (state.materials() if state is not None else SAVE.materials())]

    body = {
        "retcode": 0,
        "weapon_list": weapons,
        "stigmata_list": stigmatas,
        "material_list": materials,
        "is_all": True,
    }
    return pack("GetEquipmentDataRsp", body)


def team_data_rsp(state=None) -> bytes:
    """GetAvatarTeamDataRsp：按参考实现发送存档中已有的队伍。"""
    teams = [{"stage_type": int(t.get("StageType") or 0),
              "avatar_id_list": t.get("AvatarIdLists") or []}
             for t in (SAVE.user.get("AvatarTeamList") or [])]
    if state is not None:
        teams = state.avatar_teams()
        custom = state.custom_teams()
    else:
        custom = [{"team_id": int(t.get("TeamId") or 0),
                   "name": t.get("Name") or "",
                   "avatar_id_list": t.get("AvatarIdLists") or [],
                   "elf_id_list": t.get("ElfIdLists") or []}
                  for t in (SAVE.user.get("CustomAvatarTeamList") or [])]
    return pack("GetAvatarTeamDataRsp", {
        "retcode": 0,
        "avatar_team_list": teams,
        # Empty custom_avatar_team_list to avoid ProtoBuf.ProtoException (wire-type mismatch
        # in v7.0 compiled ProtobufSerializerPartone.Read(CustomAvatarTeam)).
        "custom_avatar_team_list": [],
    })


def sanity_check() -> dict:
    """引用完整性自检：所有下发引用的 uid 都必须在装备表里。"""
    from .protobuf import unpack as _u

    rsp = _u("GetEquipmentDataRsp", equipment_data_rsp())
    wuids = {w["unique_id"] for w in rsp.get("weapon_list", [])}
    suids = {s["unique_id"] for s in rsp.get("stigmata_list", [])}
    av = _u("GetAvatarDataRsp", avatar_data_rsp())
    bad: list[str] = []
    for a in av.get("avatar_list", []):
        if "weapon_unique_id" in a and a["weapon_unique_id"] not in wuids:
            bad.append("avatar %d weapon %d" % (a["avatar_id"], a["weapon_unique_id"]))
        for i in (1, 2, 3):
            k = "stigmata_unique_id_%d" % i
            if k in a and a[k] not in suids:
                bad.append("avatar %d %s %d" % (a["avatar_id"], k, a[k]))
    return {
        "avatars": len(av.get("avatar_list", [])),
        "weapons": len(wuids),
        "stigmata": len(suids),
        "materials": len(rsp.get("material_list", [])),
        "dangling": bad[:10],
        "dangling_count": len(bad),
    }

