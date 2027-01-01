"""Block 2 handlers: cosmetics, wiki rating rewards, weekday activities, and material shops."""
from __future__ import annotations

import json
import time
from pathlib import Path

from .cmdid70 import CMD_FULL as CMD
from .handlers_b3 import avatar_data_rsp, equipment_data_rsp
from .protobuf import pack, unpack

_CATALOG_PATH = Path(__file__).with_name('block2_catalog.json')
_CATALOG: dict | None = None

FAR_FUTURE = 2082758400
WEEKDAY_BEGIN = 1577836800  # 2020-01-01T00:00:00Z
WEEKDAY_END = 2082758400    # 2036-01-01T00:00:00Z (< INT32_MAX)


def _catalog() -> dict:
    global _CATALOG
    if _CATALOG is None:
        _CATALOG = json.loads(_CATALOG_PATH.read_text(encoding='utf-8'))
    return _CATALOG


def _current_cycle(period: str, now: int | None = None) -> str:
    now = int(time.time()) if now is None else int(now)
    if period == 'permanent':
        return 'permanent'
    tm = time.gmtime(now + 14400)
    if period == 'day':
        return f'{tm.tm_year:04d}-{tm.tm_mon:02d}-{tm.tm_mday:02d}'
    if period == 'week':
        return time.strftime('%Y-W%W', tm)
    return f'{tm.tm_year:04d}-{tm.tm_mon:02d}'


def _h_get_frame_data(_cfg, _body: bytes, _main_fn):
    cat = _catalog()
    frames = [{'id': fid, 'expire_time': 0} for fid in cat['frames']]
    return [(CMD['GetFrameDataRsp'], pack('GetFrameDataRsp', {
        'retcode': 0,
        'frame_list': frames,
        'is_all': True,
    }))]


def _h_set_frame_use(cfg, body: bytes, main_fn):
    req = unpack('SetFrameUseReq', body)
    fid = int(req.get('frame_id') or 0)
    if fid not in set(_catalog()['frames']):
        return [(CMD['SetFrameUseRsp'], pack('SetFrameUseRsp', {'retcode': 1, 'frame_id': fid}))]
    if cfg.state is not None:
        cfg.state.set_player_pref(frame_id=fid)
    return [
        (CMD['GetMainDataRsp'], main_fn()),
        (CMD['SetFrameUseRsp'], pack('SetFrameUseRsp', {'retcode': 0, 'frame_id': fid})),
    ]


def _h_get_pendant_data(_cfg, _body: bytes, _main_fn):
    cat = _catalog()
    pendants = [{'id': pid, 'end_time': FAR_FUTURE} for pid in cat['pendants']]
    return [(CMD['GetPhonePendantDataRsp'], pack('GetPhonePendantDataRsp', {
        'retcode': 0,
        'is_all': True,
        'phone_pendant_list': pendants,
    }))]


def _h_get_custom_head_data(_cfg, _body: bytes, _main_fn):
    cat = _catalog()
    heads = [{'id': hid, 'end_time': FAR_FUTURE} for hid in cat['custom_heads']]
    return [(CMD['GetCustomHeadDataRsp'], pack('GetCustomHeadDataRsp', {
        'retcode': 0,
        'is_all': True,
        'custom_head_list': heads,
    }))]


def _h_set_custom_head(cfg, body: bytes, main_fn):
    req = unpack('SetCustomHeadReq', body)
    hid = int(req.get('id') or 0)
    if hid not in set(_catalog()['custom_heads']):
        return [(CMD['SetCustomHeadRsp'], pack('SetCustomHeadRsp', {'retcode': 1}))]
    if cfg.state is not None:
        cfg.state.set_player_pref(custom_head_id=hid)
    return [
        (CMD['GetMainDataRsp'], main_fn()),
        (CMD['SetCustomHeadRsp'], pack('SetCustomHeadRsp', {'retcode': 0})),
    ]


def _h_set_self_desc(cfg, body: bytes, main_fn):
    req = unpack('SetSelfDescReq', body)
    desc = str(req.get('self_desc') or '')
    if cfg.state is not None:
        cfg.state.set_player_pref(self_desc=desc)
    return [
        (CMD['GetMainDataRsp'], main_fn()),
        (CMD['SetSelfDescRsp'], pack('SetSelfDescRsp', {'retcode': 0, 'cd_end_time': 0})),
    ]


def _h_get_wiki_data(cfg, _body: bytes, _main_fn):
    taken = cfg.state.wiki_takes() if cfg.state is not None else []
    return [(CMD['GetWikiDataRsp'], pack('GetWikiDataRsp', {
        'retcode': 0,
        'has_take_rating_reward_list': taken,
    }))]


def _h_take_wiki_reward(cfg, body: bytes, main_fn):
    req = unpack('TakeWikiRatingRewardReq', body)
    rating_id = int(req.get('rating_id') or 0)
    score = int(req.get('rating_score') or 0)
    cat = _catalog()
    rank = next((r for r in cat['wiki_ranks'] if r['id'] == rating_id), None)
    if rank is None or rank['reward_id'] <= 0:
        return [(CMD['TakeWikiRatingRewardRsp'], pack('TakeWikiRatingRewardRsp', {'retcode': 1, 'rating_id': rating_id}))]
    if score < rank['score']:
        return [(CMD['TakeWikiRatingRewardRsp'], pack('TakeWikiRatingRewardRsp', {'retcode': 3, 'rating_id': rating_id}))]
    rcfg = cat['wiki_rewards'].get(str(rank['reward_id']))
    if rcfg is None:
        return [(CMD['TakeWikiRatingRewardRsp'], pack('TakeWikiRatingRewardRsp', {'retcode': 1, 'rating_id': rating_id}))]

    exp = int(rcfg.get('exp') or 0)
    hcoin = int(rcfg.get('hcoin') or 0)
    stamina = int(rcfg.get('stamina') or 0)
    scoin = int(rcfg.get('scoin') or 0)
    items_for_state: dict[int, int] = {}
    reward_items = []
    pendant_ids = set(cat['pendants'])
    for iid, ilv, inum in (rcfg.get('items') or []):
        reward_items.append({'id': int(iid), 'level': int(ilv), 'num': int(inum)})
        if int(iid) == 100:
            scoin += int(inum)
        elif int(iid) in pendant_ids:
            continue
        else:
            items_for_state[int(iid)] = items_for_state.get(int(iid), 0) + int(inum)

    if cfg.state is not None:
        ret = cfg.state.grant_wiki_reward(rating_id, exp=exp, hcoin=hcoin, stamina=stamina, scoin=scoin, items=items_for_state)
        if ret != 0:
            return [(CMD['TakeWikiRatingRewardRsp'], pack('TakeWikiRatingRewardRsp', {'retcode': ret, 'rating_id': rating_id}))]

    reward_msg = {
        'exp': exp,
        'scoin': scoin,
        'hcoin': hcoin,
        'stamina': stamina,
        'friends_point': int(rcfg.get('fp') or 0),
        'item_list': reward_items,
    }
    return [
        (CMD['GetMainDataRsp'], main_fn()),
        (CMD['GetEquipmentDataRsp'], equipment_data_rsp(cfg.state)),
        (CMD['TakeWikiRatingRewardRsp'], pack('TakeWikiRatingRewardRsp', {
            'retcode': 0,
            'reward_list': [reward_msg],
            'rating_id': rating_id,
        })),
        (CMD['GetWikiDataRsp'], pack('GetWikiDataRsp', {
            'retcode': 0,
            'has_take_rating_reward_list': cfg.state.wiki_takes() if cfg.state is not None else [rating_id],
        })),
    ]


def _h_get_weekday_activity(_cfg, _body: bytes, _main_fn):
    cat = _catalog()
    activities = []
    for aid in cat['weekday_default_ids']:
        stages = cat['weekday_stages'].get(str(aid), [])
        activities.append({
            'activity_id': aid,
            'stage_id_list': stages,
            'enter_times': 0,
            'begin_time': WEEKDAY_BEGIN,
            'end_time': WEEKDAY_END,
            'activity_begin_time': WEEKDAY_BEGIN,
            'activity_end_time': WEEKDAY_END,
            'exchange_times': 0,
            'force_open_time': 0,
            'schedule_id': 0,
        })
    return [(CMD['GetWeekDayActivityDataRsp'], pack('GetWeekDayActivityDataRsp', {
        'retcode': 0,
        'activity_list': activities,
        'is_whole_data': True,
    }))]


def _build_shop_list_rsp(cfg) -> bytes:
    cat = _catalog()
    shops_out = []
    for s in cat['shops']:
        cycle = _current_cycle(s['period'])
        counts = cfg.state.shop_purchases_map(cycle) if cfg.state is not None else {}
        goods_out = []
        for idx, gid in enumerate(s['goods'], start=1):
            g = cat['goods'].get(str(gid))
            if g is None:
                continue
            goods_out.append({
                'goods_id': gid,
                'buy_times': counts.get((s['id'], gid), 0),
                'can_be_refresh': False,
                'refresh_time_type': 0,
                'begin_time': WEEKDAY_BEGIN,
                'end_time': WEEKDAY_END,
                'show_type': 1,
                'sort_id': idx,
                'min_level': g['min_lv'],
                'max_level': g['max_lv'],
            })
        shops_out.append({
            'shop_id': s['id'],
            'is_open': True,
            'text_map_name': s['text_key'],
            'shop_icon_path': s['icon_path'],
            'goods_list': goods_out,
            'next_auto_refresh_time': WEEKDAY_END,
            'shop_type': 1,
            'currency_list': s['currencies'],
            'shop_name': s['name'],
            'unlock_level': 1,
            'all_goods_id_list': s['goods'],
            'begin_time': WEEKDAY_BEGIN,
            'end_time': WEEKDAY_END,
            'is_show': True,
            'sort_priority': s['id'],
            'toolbar_currency_list': s['currencies'],
            'new_currency_list': s['currencies'],
        })
    return pack('GetShopListRsp', {'retcode': 0, 'shop_list': shops_out, 'is_all': True})


def _h_get_shop_list(cfg, _body: bytes, _main_fn):
    return [(CMD['GetShopListRsp'], _build_shop_list_rsp(cfg))]


def _h_buy_goods(cfg, body: bytes, main_fn):
    req = unpack('BuyGoodsReq', body)
    shop_id = int(req.get('shop_id') or 0)
    goods_id = int(req.get('goods_id') or 0)
    amount = int(req.get('goods_num') or 1)
    cat = _catalog()
    shop = next((s for s in cat['shops'] if s['id'] == shop_id and goods_id in s['goods']), None)
    if shop is None:
        shop = next((s for s in cat['shops'] if goods_id in s['goods']), None)
    g = cat['goods'].get(str(goods_id))
    if shop is None or g is None or amount <= 0 or amount > 1000:
        return [(CMD['BuyGoodsRsp'], pack('BuyGoodsRsp', {'retcode': 1, 'shop_id': shop_id, 'goods_id': goods_id}))]

    cycle = _current_cycle(shop['period'])
    free = bool(cat.get('shop_free', True))
    charge = bool(cat.get('shop_charge', False))
    max_buy = None if free else g['max_buy']

    hcoin_cost = 0
    scoin_cost = 0
    cost_items: dict[int, int] = {}
    if shop['token_gold_price'] > 0:
        scoin_cost = shop['token_gold_price'] * amount
    elif charge or not free:
        hcoin_cost = g['hcoin_cost'] * amount
        scoin_cost = g['scoin_cost'] * amount
        for mid, mnum in g['cost_items']:
            cost_items[mid] = cost_items.get(mid, 0) + mnum * amount

    gain_id = g['item_id']
    gain_num = g['item_num'] * amount
    if cfg.state is not None:
        ret, new_count = cfg.state.buy_shop_goods(
            shop['id'], goods_id, cycle, amount, max_buy,
            hcoin_cost, scoin_cost, cost_items, gain_id, gain_num,
        )
        if ret != 0:
            return [(CMD['BuyGoodsRsp'], pack('BuyGoodsRsp', {'retcode': ret, 'shop_id': shop['id'], 'goods_id': goods_id}))]
    else:
        new_count = amount

    return [
        (CMD['GetMainDataRsp'], main_fn()),
        (CMD['GetEquipmentDataRsp'], equipment_data_rsp(cfg.state)),
        (CMD['GetAvatarDataRsp'], avatar_data_rsp(cfg.state)),
        (CMD['GetShopListRsp'], _build_shop_list_rsp(cfg)),
        (CMD['BuyGoodsRsp'], pack('BuyGoodsRsp', {
            'retcode': 0,
            'shop_id': shop['id'],
            'goods_id': goods_id,
            'goods_buy_times': new_count,
            'item_id': gain_id,
            'level': g['item_level'],
            'num': gain_num,
        })),
    ]


_HANDLERS = {
    CMD['GetFrameDataReq']: _h_get_frame_data,
    CMD['SetFrameUseReq']: _h_set_frame_use,
    CMD['GetPhonePendantDataReq']: _h_get_pendant_data,
    CMD['GetCustomHeadDataReq']: _h_get_custom_head_data,
    CMD['SetCustomHeadReq']: _h_set_custom_head,
    CMD['SetSelfDescReq']: _h_set_self_desc,
    CMD['GetWikiDataReq']: _h_get_wiki_data,
    CMD['TakeWikiRatingRewardReq']: _h_take_wiki_reward,
    CMD['GetWeekDayActivityDataReq']: _h_get_weekday_activity,
    CMD['GetShopListReq']: _h_get_shop_list,
    CMD['BuyGoodsReq']: _h_buy_goods,
}


def handle_block2_packet(cfg, cmd_id: int, body: bytes, main_fn) -> list[tuple[int, bytes]] | None:
    fn = _HANDLERS.get(cmd_id)
    if fn is None:
        return None
    return fn(cfg, body, main_fn)
