"""Block 9 handlers: DLC (APHO 1), DLCTower, ScDLCAvatarOps, ScDLCTower & Elf growth."""

from __future__ import annotations

import json
from pathlib import Path

from .block7_70 import _scdlc_defaults, build_elf_data_rsp
from .cmdid70 import CMD_FULL as CMD
from .protobuf import pack, unpack

_DIR = Path(__file__).resolve().parent
BLOCK9_CATALOG: dict = json.loads((_DIR / "block9_catalog.json").read_text(encoding="utf-8"))


def _dlc_defaults() -> dict[int, dict]:
    out: dict[int, dict] = {}
    for aid in BLOCK9_CATALOG["dlc_avatars"]:
        out[int(aid)] = {"talents": [], "equip_talents": []}
    return out


def handle_block9_packet(cfg, cmd_id: int, body: bytes) -> list[tuple[int, bytes]] | None:
    """Handle Block 9 CmdIDs; return None if cmd_id is not handled here."""
    state = cfg.state
    if state is None:
        return None

    # --- DLC (APHO 1) ---
    if cmd_id == CMD["GetDLCReq"]:
        prefs = state.profile_prefs()
        return [(CMD["GetDLCRsp"], pack("GetDLCRsp", {
            "retcode": 0,
            "name": prefs["nickname"] or "开源免费",
            "level": 40,
            "exp": 0,
            "has_take_reward_level": 40,
        }))]

    if cmd_id == CMD["GetDLCAvatarReq"]:
        avatars = state.dlc_avatars(_dlc_defaults())
        return [(CMD["GetDLCAvatarRsp"], pack("GetDLCAvatarRsp", {
            "retcode": 0,
            "avatar_list": [
                {
                    "avatar_id": a["avatar_id"],
                    "talent_list": a["talents"],
                    "equip_talent_list": a["equip_talents"],
                }
                for a in avatars
            ],
        }))]

    if cmd_id == CMD["EquipDLCAvatarTalentReq"]:
        req = unpack("EquipDLCAvatarTalentReq", body)
        aid = int(req.get("avatar_id") or 0)
        eq = [int(x) for x in (req.get("equip_talent_list") or [])]
        state.dlc_avatars(_dlc_defaults())
        state.update_dlc_avatar(aid, equip_talents=eq)
        return [(CMD["EquipDLCAvatarTalentRsp"], pack("EquipDLCAvatarTalentRsp", {"retcode": 0}))]

    if cmd_id == CMD["LevelUpDLCAvatarTalentReq"]:
        req = unpack("LevelUpDLCAvatarTalentReq", body)
        tid = int(req.get("talent_id") or 0)
        target_lv = int(req.get("target_level") or 5)
        for av in state.dlc_avatars(_dlc_defaults()):
            for t in av["talents"]:
                if int(t["talent_id"]) == tid:
                    t["level"] = max(int(t["level"]), target_lv)
                    state.update_dlc_avatar(av["avatar_id"], talents=av["talents"])
                    break
        return [(CMD["LevelUpDLCAvatarTalentRsp"], pack("LevelUpDLCAvatarTalentRsp", {
            "retcode": 0,
            "talent_id": tid,
        }))]

    # --- DLCTower (APHO 1) ---
    if cmd_id == CMD["GetDLCTowerReq"]:
        sched = state.gm_config('tower_dlc', BLOCK9_CATALOG["dlc_tower_schedule"])
        st = state.dlc_tower(int(sched["id"]))
        return [(CMD["GetDLCTowerRsp"], pack("GetDLCTowerRsp", {
            "retcode": 0,
            "schedule_id": st["schedule_id"],
            "progress": st["progress"],
            "max_progress": st["max_progress"],
            "tower_cost_time": 0,
            "avatar_revive_times": 0,
            "floor_max_score_list": [
                {"floor": k, "max_score": v} for k, v in sorted(st["floor_scores"].items())
            ],
        }))]

    if cmd_id == CMD["DLCTowerStageBeginReq"]:
        sched = state.gm_config('tower_dlc', BLOCK9_CATALOG["dlc_tower_schedule"])
        st = state.dlc_tower(int(sched["id"]))
        return [(CMD["DLCTowerStageBeginRsp"], pack("DLCTowerStageBeginRsp", {
            "retcode": 0,
            "progress": st["progress"],
        }))]

    if cmd_id == CMD["DLCTowerStageEndReq"]:
        req = unpack("DLCTowerStageEndReq", body)
        sched = state.gm_config('tower_dlc', BLOCK9_CATALOG["dlc_tower_schedule"])
        st = state.dlc_tower(int(sched["id"]))
        end_status = int(req.get("end_status") or 0)
        floor = int(req.get("progress") or st["progress"] + 1)
        pass_time = int(req.get("stage_pass_time") or 0)
        score = max(1000, 10000 - pass_time * 10)
        is_new = False
        if end_status == 1:  # StageWin
            if floor > st["progress"]:
                st["progress"] = min(int(sched["max_floor"]), floor)
            if st["progress"] > st["max_progress"]:
                st["max_progress"] = st["progress"]
            prev = st["floor_scores"].get(floor, 0)
            if score > prev:
                st["floor_scores"][floor] = score
                is_new = True
            state.save_dlc_tower(st)
        return [(CMD["DLCTowerStageEndRsp"], pack("DLCTowerStageEndRsp", {
            "retcode": 0,
            "progress": st["progress"],
            "end_progress": st["progress"],
            "score": score,
            "is_new_record": is_new,
            "reward_data": {},
        }))]

    if cmd_id == CMD["ResetDLCTowerProgressReq"]:
        sched = state.gm_config('tower_dlc', BLOCK9_CATALOG["dlc_tower_schedule"])
        st = state.dlc_tower(int(sched["id"]))
        st["progress"] = 0
        state.save_dlc_tower(st)
        return [(CMD["ResetDLCTowerProgressRsp"], pack("ResetDLCTowerProgressRsp", {"retcode": 0}))]

    if cmd_id == CMD["GetDLCTowerRankReq"]:
        return [(CMD["GetDLCTowerRankRsp"], pack("GetDLCTowerRankRsp", {
            "retcode": 0,
            "rank_data": {"is_feature_closed": False, "my_rank_type": 1, "my_score": 0, "my_rank": 1},
        }))]

    # --- ScDLCAvatarOps & ScDLCTower (APHO 2) ---
    if cmd_id == CMD["EquipScDLCAvatarTalentReq"]:
        req = unpack("EquipScDLCAvatarTalentReq", body)
        aid = int(req.get("avatar_id") or 0)
        eq = [int(x) for x in (req.get("equip_talent_list") or [])]
        state.scdlc_avatars(_scdlc_defaults())
        state.update_scdlc_avatar(aid, equip_talents=eq)
        return [(CMD["EquipScDLCAvatarTalentRsp"], pack("EquipScDLCAvatarTalentRsp", {"retcode": 0}))]

    if cmd_id == CMD["LevelUpScDLCAvatarReq"]:
        req = unpack("LevelUpScDLCAvatarReq", body)
        aid = int(req.get("avatar_id") or 0)
        avs = {a["avatar_id"]: a for a in state.scdlc_avatars(_scdlc_defaults())}
        cur_lv = int((avs.get(aid) or {}).get("level") or 90)
        if cur_lv < 90:
            state.update_scdlc_avatar(aid, level=cur_lv + 1)
        return [(CMD["LevelUpScDLCAvatarRsp"], pack("LevelUpScDLCAvatarRsp", {"retcode": 0}))]

    if cmd_id == CMD["LevelUpScDLCTalentReq"]:
        req = unpack("LevelUpScDLCTalentReq", body)
        aid = int(req.get("avatar_id") or 0)
        tid = int(req.get("talent_id") or 0)
        avs = {a["avatar_id"]: a for a in state.scdlc_avatars(_scdlc_defaults())}
        if aid in avs:
            tl = avs[aid]["talents"]
            for t in tl:
                if int(t["talent_id"]) == tid and int(t["talent_level"]) < 5:
                    t["talent_level"] = int(t["talent_level"]) + 1
            state.update_scdlc_avatar(aid, talents=tl)
        return [(CMD["LevelUpScDLCTalentRsp"], pack("LevelUpScDLCTalentRsp", {"retcode": 0}))]

    if cmd_id == CMD["GetScDLCTowerReq"]:
        sched = state.gm_config('tower_scdlc', BLOCK9_CATALOG["scdlc_tower_schedule"])
        st = state.scdlc_tower(int(sched["id"]), int(sched["max_floor"]))
        return [(CMD["GetScDLCTowerRsp"], pack("GetScDLCTowerRsp", {
            "retcode": 0,
            "schedule_id": st["schedule_id"],
            "cur_floor": st["cur_floor"],
            "max_floor": st["max_floor"],
            "max_score": st["max_score"],
            "avatar_revive_times": 0,
            "sc_dlc_fever_score": 0,
            "sc_dlc_climax_score": 0,
            "max_can_sweep_floor": st["cur_floor"],
        }))]

    if cmd_id == CMD["ScDLCTowerStageBeginReq"]:
        sched = state.gm_config('tower_scdlc', BLOCK9_CATALOG["scdlc_tower_schedule"])
        st = state.scdlc_tower(int(sched["id"]), int(sched["max_floor"]))
        return [(CMD["ScDLCTowerStageBeginRsp"], pack("ScDLCTowerStageBeginRsp", {
            "retcode": 0,
            "cur_floor": st["cur_floor"] + 1,
        }))]

    if cmd_id == CMD["ScDLCTowerStageEndReq"]:
        req = unpack("ScDLCTowerStageEndReq", body)
        sched = state.gm_config('tower_scdlc', BLOCK9_CATALOG["scdlc_tower_schedule"])
        st = state.scdlc_tower(int(sched["id"]), int(sched["max_floor"]))
        end_status = int(req.get("end_status") or 0)
        floor = int(req.get("floor") or (st["cur_floor"] + 1))
        score = int(req.get("score") or 0)
        if end_status == 1:  # StageWin
            st["cur_floor"] = min(st["max_floor"], max(st["cur_floor"], floor))
            st["max_score"] = max(st["max_score"], score)
            state.save_scdlc_tower(st)
        return [(CMD["ScDLCTowerStageEndRsp"], pack("ScDLCTowerStageEndRsp", {
            "retcode": 0,
            "reward_data": {},
            "score": score,
            "floor": st["cur_floor"],
            "settle_floor": floor,
        }))]

    if cmd_id == CMD["GetScDLCTowerRankReq"]:
        return [(CMD["GetScDLCTowerRankRsp"], pack("GetScDLCTowerRankRsp", {
            "retcode": 0,
            "rank_percent": 0,
            "rank": 1,
        }))]

    if cmd_id == CMD["ScDLCSweepTowerReq"]:
        return [(CMD["ScDLCSweepTowerRsp"], pack("ScDLCSweepTowerRsp", {"retcode": 0}))]

    # --- Elf Growth ---
    if cmd_id == CMD["ElfSkillLevelUpReq"]:
        req = unpack("ElfSkillLevelUpReq", body)
        eid = int(req.get("elf_id") or 0)
        sid = int(req.get("elf_skill_id") or 0)
        cur = state.elf_progress().get(eid)
        old_lv = int((cur or {}).get("skills", {}).get(str(sid), 1)) if cur else 1
        new_lv = old_lv + 1
        state.update_elf(eid, skills={sid: new_lv})
        return [
            (CMD["GetElfDataRsp"], build_elf_data_rsp(state)),
            (CMD["ElfSkillLevelUpRsp"], pack("ElfSkillLevelUpRsp", {
                "retcode": 0,
                "elf_skill": {"skill_id": sid, "skill_level": new_lv},
            })),
        ]

    if cmd_id == CMD["ElfStarUpReq"]:
        req = unpack("ElfStarUpReq", body)
        eid = int(req.get("elf_id") or 0)
        cur = state.update_elf(eid)
        state.update_elf(eid, star=min(4, cur["star"] + 1))
        return [
            (CMD["GetElfDataRsp"], build_elf_data_rsp(state)),
            (CMD["ElfStarUpRsp"], pack("ElfStarUpRsp", {"retcode": 0, "elf_id": eid, "is_unlock": True})),
        ]

    if cmd_id == CMD["AddElfExpByMaterialReq"]:
        req = unpack("AddElfExpByMaterialReq", body)
        eid = int(req.get("elf_id") or 0)
        num = max(1, int(req.get("material_num") or 1))
        cur = state.update_elf(eid)
        old_lv, old_exp = cur["level"], cur["exp"]
        state.update_elf(eid, level=min(80, old_lv + 1), exp=old_exp + num * 100)
        return [
            (CMD["GetElfDataRsp"], build_elf_data_rsp(state)),
            (CMD["AddElfExpByMaterialRsp"], pack("AddElfExpByMaterialRsp", {
                "retcode": 0,
                "old_level": old_lv,
                "old_exp": old_exp,
            })),
        ]

    return None
