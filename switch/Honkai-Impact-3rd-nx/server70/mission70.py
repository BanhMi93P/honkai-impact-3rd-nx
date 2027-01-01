"""Mission list builder and reward claiming aligned with server-v2."""
from __future__ import annotations

import json
import os
from pathlib import Path

from .cmdid70 import CMD_FULL as CMD
from .proto70 import encode_message
from .protobuf import pack, unpack

MISSION_STATUS_DOING = 2
MISSION_STATUS_FINISH = 3
MISSION_STATUS_CLOSE = 5

MISSION_END_TIME = 2073239999
MISSION_BEGIN_TIME = 1700000000

_CATALOG_DIR = Path(__file__).resolve().parent
_MISSIONS: list[list[int]] | None = None
_MISSION_BY_ID: dict[int, tuple[int, int, int]] | None = None
_REWARDS: dict[str, dict] | None = None
_RSP_CACHE: dict[tuple[str, frozenset[int]], bytes] = {}


def _load_missions() -> list[list[int]]:
    global _MISSIONS, _MISSION_BY_ID
    if _MISSIONS is None:
        raw = json.loads((_CATALOG_DIR / 'mission_catalog.json').read_text(encoding='utf-8'))
        _MISSIONS = raw
        _MISSION_BY_ID = {int(row[0]): (int(row[1]), int(row[2]), int(row[3])) for row in raw}
    return _MISSIONS


def _mission_map() -> dict[int, tuple[int, int, int]]:
    _load_missions()
    assert _MISSION_BY_ID is not None
    return _MISSION_BY_ID


def _load_rewards() -> dict[str, dict]:
    global _REWARDS
    if _REWARDS is None:
        _REWARDS = json.loads((_CATALOG_DIR / 'reward_catalog.json').read_text(encoding='utf-8'))
    return _REWARDS


def _mission_mode() -> str:
    val = os.environ.get('BH70_MISSION_ACH', 'all').strip().lower()
    return val if val in ('all', '0') else 'all'


def build_mission_data_rsp(state=None) -> bytes:
    """Build GetMissionDataRsp(113) with daily rows only to avoid 486KB storm on global v7.0."""
    if state is not None:
        import time as _time
        from .block5_70 import build_daily_mission_rows
        all_rows = list(build_daily_mission_rows(state, int(_time.time())))
    else:
        all_rows = []
    return encode_message({1: 0, 2: all_rows, 7: True})


def handle_get_mission_reward(cfg, body: bytes, build_main_data_fn) -> list[tuple[int, bytes]]:
    """Handle GetMissionRewardReq(114) -> GetMissionRewardRsp(115) + sync pushes."""
    req = unpack('GetMissionRewardReq', body)
    ids = [int(x) for x in (req.get('mission_id_list') or [])]
    missions = _mission_map()
    rewards = _load_rewards()

    if not ids or len(ids) > 100 or len(set(ids)) != len(ids):
        return [(CMD['GetMissionRewardRsp'], pack('GetMissionRewardRsp', {'retcode': 1}))]

    from .block5_70 import BLOCK5_CATALOG, sync_duty_notify
    import time as _time
    now = int(_time.time())
    daily_map = {int(m['id']): int(m['reward_id']) for m in BLOCK5_CATALOG['daily_missions']}
    b5_rewards = BLOCK5_CATALOG.get('rewards', {})

    for mid in ids:
        info = missions.get(mid)
        rid = info[2] if info is not None else daily_map.get(mid)
        if rid is None:
            return [(CMD['GetMissionRewardRsp'], pack('GetMissionRewardRsp', {'retcode': 1}))]
        if rid > 0 and str(rid) not in rewards and str(rid) not in b5_rewards:
            return [(CMD['GetMissionRewardRsp'], pack('GetMissionRewardRsp', {'retcode': 1}))]

    state = getattr(cfg, 'state', None)
    taken = state.mission_takes() if state is not None else set()
    daily_taken = set(state.daily_state(now)['claimed']) if state is not None else set()

    total_exp = 0
    total_scoin = 0
    total_hcoin = 0
    total_stamina = 0
    total_fp = 0
    total_duty = 0
    items_agg: dict[tuple[int, int], int] = {}
    items_for_state: dict[int, int] = {}
    granted: list[int] = []
    granted_daily: list[int] = []

    for mid in ids:
        is_daily = mid in daily_map and mid not in missions
        if (is_daily and mid in daily_taken) or (not is_daily and mid in taken):
            continue
        rid = daily_map[mid] if is_daily else missions[mid][2]
        if rid > 0:
            rcfg = b5_rewards.get(str(rid)) or rewards[str(rid)]
            total_exp += int(rcfg.get('exp') or 0)
            total_scoin += int(rcfg.get('scoin') or 0)
            total_hcoin += int(rcfg.get('hcoin') or 0)
            total_stamina += int(rcfg.get('stamina') or 0)
            total_fp += int(rcfg.get('fp') or 0)
            total_duty += int(rcfg.get('duty') or 0)
            for iid, ilv, inum in (rcfg.get('items') or []):
                key = (int(iid), int(ilv))
                items_agg[key] = items_agg.get(key, 0) + int(inum)
                if int(iid) == 100:
                    total_scoin += int(inum)
                else:
                    items_for_state[int(iid)] = items_for_state.get(int(iid), 0) + int(inum)
        if is_daily:
            granted_daily.append(mid)
        else:
            granted.append(mid)

    all_granted = granted + granted_daily
    if state is not None and all_granted:
        ok = state.grant_mission_rewards(
            granted,
            exp=total_exp,
            hcoin=total_hcoin,
            stamina=total_stamina,
            scoin=total_scoin,
            items=items_for_state,
        )
        if not ok:
            return [(CMD['GetMissionRewardRsp'], pack('GetMissionRewardRsp', {'retcode': 2}))]
        if granted_daily or total_duty > 0:
            state.claim_daily_missions(granted_daily, total_duty, now)

    reward_msg = {
        'exp': total_exp,
        'scoin': total_scoin,
        'hcoin': total_hcoin,
        'stamina': total_stamina,
        'friends_point': total_fp,
        'item_list': [
            {'id': iid, 'level': ilv, 'num': inum}
            for (iid, ilv), inum in items_agg.items()
        ],
    }
    rsp = pack('GetMissionRewardRsp', {
        'retcode': 0,
        'reward_data': reward_msg,
        'mission_id_list': all_granted,
        'reward_unlock_time': 0,
    })
    out = [(CMD['GetMissionRewardRsp'], rsp)]
    if all_granted:
        out.append((CMD['GetMissionDataRsp'], build_mission_data_rsp(state)))
        out.append((CMD['GetMainDataRsp'], build_main_data_fn()))
        if state is not None and (granted_daily or total_duty > 0):
            out.append((CMD['SyncDutyNotify'], sync_duty_notify(state, now)))
    return out
