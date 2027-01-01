"""Durable local player state; the imported save remains a read-only seed."""
from __future__ import annotations

import base64
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import time

from .save70 import SAVE

LEVEL_EXP = json.loads(Path(__file__).with_name('player_level_exp.json').read_text(encoding='utf-8'))
MAX_PLAYER_EXP = sum(LEVEL_EXP) - 1
PLAYER_STAMINA_LIMIT = json.loads(Path(__file__).with_name('player_stamina_limit.json').read_text(encoding='utf-8'))
AVATAR_LEVEL_EXP = json.loads(Path(__file__).with_name('avatar_level_exp.json').read_text(encoding='utf-8'))
STAMINA_RECOVER_SECONDS = 360
DROP_CATALOG = json.loads(Path(__file__).with_name('drop_catalog.json').read_text(encoding='utf-8'))
REWARD_CATALOG = json.loads(Path(__file__).with_name('reward_catalog.json').read_text(encoding='utf-8'))
ULTRA_REWARD_TABLE = json.loads(Path(__file__).with_name('ultra_reward_table.json').read_text(encoding='utf-8'))
CHALLENGE_REWARDS = json.loads(Path(__file__).with_name('challenge_rewards.json').read_text(encoding='utf-8'))


def player_level(exp: int):
    """Apply the reference PlayerLevelData.CalculateLevel to cumulative EXP."""
    remaining = min(max(int(exp), 0), MAX_PLAYER_EXP)
    level = 1
    for threshold in LEVEL_EXP:
        if remaining < 1:
            break
        if remaining >= threshold:
            level += 1
            remaining -= threshold
    return level, remaining


def avatar_level(level: int, exp: int):
    """Match the reference AvatarLevelData.CalculateLevel."""
    level = max(1, min(int(level), len(AVATAR_LEVEL_EXP)))
    remaining = max(0, int(exp))
    for required in AVATAR_LEVEL_EXP[level - 1:]:
        if remaining < 1:
            break
        if remaining < required:
            break
        if remaining >= required:
            if level == len(AVATAR_LEVEL_EXP):
                remaining = required
                break
            level += 1
            remaining -= required
    return level, remaining


class PlayerState:
    def gm_owned_dresses(self):
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS gm_owned_dresses (uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL, dress_id INTEGER NOT NULL, PRIMARY KEY(uid,avatar_id,dress_id))')
            result = {}
            for row in db.execute('SELECT avatar_id,dress_id FROM gm_owned_dresses WHERE uid=?', (self.uid,)):
                result.setdefault(int(row[0]), []).append(int(row[1]))
            return result

    def gm_grant_dresses(self, rows):
        self.gm_owned_dresses()
        with closing(self._connect()) as db, db:
            db.executemany('INSERT OR IGNORE INTO gm_owned_dresses VALUES(?,?,?)',
                           [(self.uid, int(a), int(d)) for a,d in rows])

    def gm_owned_elfs(self):
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS gm_owned_elfs (uid INTEGER NOT NULL, elf_id INTEGER NOT NULL, star INTEGER NOT NULL, PRIMARY KEY(uid,elf_id))')
            return [(int(r[0]),int(r[1])) for r in db.execute('SELECT elf_id,star FROM gm_owned_elfs WHERE uid=?', (self.uid,))]

    def gm_grant_elfs(self, rows):
        self.gm_owned_elfs()
        with closing(self._connect()) as db, db:
            db.executemany('INSERT OR IGNORE INTO gm_owned_elfs VALUES(?,?,?)',
                           [(self.uid,int(i),int(star)) for i,star in rows])

    def gm_config(self, key, default=None):
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS gm_config (uid INTEGER NOT NULL, key TEXT NOT NULL, value TEXT NOT NULL, PRIMARY KEY(uid,key))')
            row = db.execute('SELECT value FROM gm_config WHERE uid=? AND key=?', (self.uid, key)).fetchone()
            return json.loads(row[0]) if row else default

    def gm_save_config(self, key, value):
        self.gm_config(key)
        with closing(self._connect()) as db, db:
            db.execute('INSERT INTO gm_config VALUES(?,?,?) ON CONFLICT(uid,key) DO UPDATE SET value=excluded.value',
                       (self.uid, key, json.dumps(value, ensure_ascii=False)))

    def gm_weather(self):
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS gm_weather (uid INTEGER PRIMARY KEY, condition INTEGER NOT NULL, temp INTEGER NOT NULL)')
            row = db.execute('SELECT condition,temp FROM gm_weather WHERE uid=?', (self.uid,)).fetchone()
            return dict(row) if row else {'condition': 1, 'temp': 22}

    def gm_set_weather(self, condition, temp):
        condition, temp = int(condition), int(temp)
        if not 0 <= condition <= 8 or not -100 <= temp <= 100:
            raise ValueError('天气或温度超出范围')
        self.gm_weather()
        mapping = (1, 1, 2, 2, 7, 2, 2, 3, 3)
        with closing(self._connect()) as db, db:
            db.execute('BEGIN IMMEDIATE')
            db.execute('INSERT OR REPLACE INTO gm_weather VALUES(?,?,?)', (self.uid, condition, temp))
            db.execute('CREATE TABLE IF NOT EXISTS gm_theme (uid INTEGER PRIMARY KEY, warship_id INTEGER NOT NULL, weather_fixed INTEGER NOT NULL, weather_idx INTEGER NOT NULL)')
            row = db.execute('SELECT warship_id FROM gm_theme WHERE uid=?', (self.uid,)).fetchone()
            db.execute('INSERT OR REPLACE INTO gm_theme VALUES(?,?,?,?)', (self.uid, row[0] if row else 0, 1, mapping[condition]))

    def gm_theme(self):
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS gm_theme (uid INTEGER PRIMARY KEY, warship_id INTEGER NOT NULL, weather_fixed INTEGER NOT NULL, weather_idx INTEGER NOT NULL)')
            row = db.execute('SELECT warship_id,weather_fixed,weather_idx FROM gm_theme WHERE uid=?', (self.uid,)).fetchone()
            return dict(row) if row else None

    def gm_set_theme(self, warship_id, weather_fixed, weather_idx):
        self.gm_theme()
        with closing(self._connect()) as db, db:
            db.execute('INSERT OR REPLACE INTO gm_theme VALUES(?,?,?,?)', (self.uid, warship_id, int(weather_fixed), weather_idx))

    def gm_set(self, field, value):
        value = int(value)
        if not 0 <= value <= 2147483647 or field not in ('hcoin', 'stamina', 'exp', 'scoin'):
            raise ValueError('无效的字段或数值')
        if field == 'exp' and value > MAX_PLAYER_EXP:
            raise ValueError('经验超过上限')
        with closing(self._connect()) as db, db:
            if field == 'scoin':
                db.execute('INSERT INTO materials VALUES(?,?,?) ON CONFLICT(uid,item_id) DO UPDATE SET num=excluded.num', (self.uid, 100, value))
            else:
                db.execute('UPDATE players SET ' + field + '=? WHERE uid=?', (value, self.uid))
                if field == 'stamina':
                    db.execute('UPDATE stamina_clock SET updated_at=? WHERE uid=?', (int(time.time()), self.uid))

    def gm_grant(self, kind, item_id, amount=1, level=1):
        item_id, amount = int(item_id), int(amount)
        if item_id <= 0 or not 1 <= amount <= (2147483647 if kind == 'material' else 10000):
            raise ValueError('无效 ID 或数量')
        if not 1 <= int(level) <= 100:
            raise ValueError('装备等级无效')
        with closing(self._connect()) as db:
            db.execute('BEGIN IMMEDIATE')
            try:
                if kind == 'material':
                    db.execute('INSERT INTO materials VALUES(?,?,?) ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num', (self.uid,item_id,amount))
                    result = amount
                elif kind == 'avatar':
                    if item_id in {int(a.get('AvatarId') or 0) for a in SAVE.avatars()}:
                        raise ValueError('角色已在初始存档中')
                    db.execute('INSERT INTO owned_avatars VALUES(?,?,?)', (self.uid,item_id,2))
                    result = item_id
                elif kind in ('weapon','stigmata'):
                    table = 'owned_weapons' if kind == 'weapon' else 'owned_stigmata'
                    seed = SAVE.weapons() if kind == 'weapon' else SAVE.stigmata()
                    seed_max = max((int(x.get('UniqueId') or 0) for x in seed), default=0)
                    last = db.execute('SELECT COALESCE(MAX(unique_id),0) FROM ' + table + ' WHERE uid=?', (self.uid,)).fetchone()[0]
                    first = max(seed_max, last) + 1
                    db.executemany('INSERT INTO ' + table + ' VALUES(?,?,?,?,?)', [(self.uid, first+i, item_id, int(level), 0) for i in range(amount)])
                    result = first
                else:
                    raise ValueError('未知物品类型')
                db.commit()
                return result
            except Exception:
                db.rollback()
                raise

    def __init__(self, path: Path, uid: int):
        self.path = Path(path)
        self.uid = int(uid)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with closing(self._connect()) as db, db:
            db.executescript("""
                CREATE TABLE IF NOT EXISTS players (
                    uid INTEGER PRIMARY KEY, exp INTEGER NOT NULL,
                    hcoin INTEGER NOT NULL, stamina INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS materials (
                    uid INTEGER NOT NULL, item_id INTEGER NOT NULL, num INTEGER NOT NULL,
                    PRIMARY KEY (uid, item_id)
                );
                CREATE TABLE IF NOT EXISTS client_data (
                    uid INTEGER NOT NULL, type INTEGER NOT NULL, id INTEGER NOT NULL,
                    data BLOB NOT NULL, PRIMARY KEY (uid, type, id)
                );
                CREATE TABLE IF NOT EXISTS stages (
                    uid INTEGER NOT NULL, stage_id INTEGER NOT NULL,
                    progress INTEGER NOT NULL, enter_times INTEGER NOT NULL,
                    is_done INTEGER NOT NULL, challenges TEXT NOT NULL,
                    PRIMARY KEY (uid, stage_id)
                );
                CREATE TABLE IF NOT EXISTS active_stage (
                    uid INTEGER PRIMARY KEY, stage_id INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS finished_guides (
                    uid INTEGER NOT NULL, guide_id INTEGER NOT NULL,
                    PRIMARY KEY (uid, guide_id)
                );
                CREATE TABLE IF NOT EXISTS stamina_clock (
                    uid INTEGER PRIMARY KEY, updated_at INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS avatar_progress (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    level INTEGER NOT NULL, exp INTEGER NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS active_stage_avatars (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS avatar_teams (
                    uid INTEGER NOT NULL, stage_type INTEGER NOT NULL, avatar_ids TEXT NOT NULL,
                    PRIMARY KEY(uid, stage_type)
                );
                CREATE TABLE IF NOT EXISTS avatar_fragments (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL, num INTEGER NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS mission_takes (
                    uid INTEGER NOT NULL, mission_id INTEGER NOT NULL,
                    PRIMARY KEY(uid, mission_id)
                );
                CREATE TABLE IF NOT EXISTS avatar_meta (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    star INTEGER NOT NULL, sub_star INTEGER NOT NULL,
                    dress_id INTEGER NOT NULL, weapon_uid INTEGER NOT NULL,
                    stigmata_uid_1 INTEGER NOT NULL, stigmata_uid_2 INTEGER NOT NULL,
                    stigmata_uid_3 INTEGER NOT NULL, skills_json TEXT NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS equipment_progress (
                    uid INTEGER NOT NULL, equip_type INTEGER NOT NULL,
                    unique_id INTEGER NOT NULL, level INTEGER NOT NULL,
                    exp INTEGER NOT NULL,
                    PRIMARY KEY(uid, equip_type, unique_id)
                );
                CREATE TABLE IF NOT EXISTS custom_teams (
                    uid INTEGER NOT NULL, team_id INTEGER NOT NULL,
                    name TEXT NOT NULL, avatar_ids TEXT NOT NULL,
                    elf_ids TEXT NOT NULL,
                    PRIMARY KEY(uid, team_id)
                );
                CREATE TABLE IF NOT EXISTS player_prefs (
                    uid INTEGER PRIMARY KEY,
                    frame_id INTEGER NOT NULL,
                    custom_head_id INTEGER NOT NULL,
                    pendant_id INTEGER NOT NULL,
                    self_desc TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS wiki_takes (
                    uid INTEGER NOT NULL, rating_id INTEGER NOT NULL,
                    PRIMARY KEY(uid, rating_id)
                );
                CREATE TABLE IF NOT EXISTS shop_purchases (
                    uid INTEGER NOT NULL, shop_id INTEGER NOT NULL,
                    goods_id INTEGER NOT NULL, cycle TEXT NOT NULL,
                    count INTEGER NOT NULL,
                    PRIMARY KEY(uid, shop_id, goods_id, cycle)
                );
                CREATE TABLE IF NOT EXISTS owned_weapons (
                    uid INTEGER NOT NULL, unique_id INTEGER NOT NULL,
                    weapon_id INTEGER NOT NULL, level INTEGER NOT NULL, exp INTEGER NOT NULL,
                    PRIMARY KEY(uid, unique_id)
                );
                CREATE TABLE IF NOT EXISTS owned_stigmata (
                    uid INTEGER NOT NULL, unique_id INTEGER NOT NULL,
                    stigmata_id INTEGER NOT NULL, level INTEGER NOT NULL, exp INTEGER NOT NULL,
                    PRIMARY KEY(uid, unique_id)
                );
                CREATE TABLE IF NOT EXISTS owned_avatars (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    star INTEGER NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS gacha_progress (
                    uid INTEGER NOT NULL, gacha_type INTEGER NOT NULL,
                    guarantee_counter INTEGER NOT NULL, up_guarantee_counter INTEGER NOT NULL,
                    ex_energy INTEGER NOT NULL, ex_reward_taken INTEGER NOT NULL,
                    optional_sub_id INTEGER NOT NULL,
                    PRIMARY KEY(uid, gacha_type)
                );
                CREATE TABLE IF NOT EXISTS gacha_logs (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    uid INTEGER NOT NULL, gacha_type INTEGER NOT NULL,
                    created_at INTEGER NOT NULL, item_id INTEGER NOT NULL,
                    level INTEGER NOT NULL, num INTEGER NOT NULL, is_rare INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS ultra_endless_scores (
                    uid INTEGER NOT NULL, schedule_id INTEGER NOT NULL,
                    site_id INTEGER NOT NULL, floor INTEGER NOT NULL,
                    max_score INTEGER NOT NULL,
                    PRIMARY KEY(uid, schedule_id, site_id, floor)
                );
                CREATE TABLE IF NOT EXISTS ex_boss_progress (
                    uid INTEGER NOT NULL, schedule_id INTEGER NOT NULL,
                    boss_id INTEGER NOT NULL, best_score INTEGER NOT NULL,
                    enter_times INTEGER NOT NULL,
                    PRIMARY KEY(uid, schedule_id, boss_id)
                );
                CREATE TABLE IF NOT EXISTS endless_prefs (
                    uid INTEGER PRIMARY KEY,
                    selected_type INTEGER NOT NULL,
                    group_level INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS daily_state (
                    uid INTEGER PRIMARY KEY,
                    day_id INTEGER NOT NULL,
                    week_id INTEGER NOT NULL,
                    daily_exp INTEGER NOT NULL,
                    weekly_exp INTEGER NOT NULL,
                    progress_json TEXT NOT NULL,
                    claimed_json TEXT NOT NULL,
                    duty_claimed_json TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS dorm_state (
                    uid INTEGER PRIMARY KEY,
                    houses_json TEXT NOT NULL,
                    depot_json TEXT NOT NULL,
                    unlock_furniture_json TEXT NOT NULL,
                    unlock_avatars_json TEXT NOT NULL,
                    finish_talks_json TEXT NOT NULL,
                    facility_json TEXT NOT NULL,
                    show_house INTEGER NOT NULL,
                    show_room INTEGER NOT NULL,
                    visit_avatar INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS grand_keys (
                    uid INTEGER NOT NULL, key_id INTEGER NOT NULL,
                    level INTEGER NOT NULL, breach_level INTEGER NOT NULL,
                    skill_id INTEGER NOT NULL, end_time INTEGER NOT NULL,
                    PRIMARY KEY(uid, key_id)
                );
                CREATE TABLE IF NOT EXISTS stigmata_runes (
                    uid INTEGER NOT NULL, unique_id INTEGER NOT NULL,
                    slot_num INTEGER NOT NULL, runes_json TEXT NOT NULL,
                    wait_runes_json TEXT NOT NULL,
                    PRIMARY KEY(uid, unique_id)
                );
                CREATE TABLE IF NOT EXISTS login_activity_takes (
                    uid INTEGER NOT NULL, activity_id INTEGER NOT NULL,
                    take_days INTEGER NOT NULL, reward_type INTEGER NOT NULL,
                    PRIMARY KEY(uid, activity_id, take_days, reward_type)
                );
                CREATE TABLE IF NOT EXISTS profile_prefs (
                    uid INTEGER PRIMARY KEY,
                    nickname TEXT NOT NULL,
                    birthday INTEGER NOT NULL,
                    assistant_avatar_id INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS medal_equip (
                    uid INTEGER PRIMARY KEY,
                    on_medal_id INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS ow_entity_states (
                    uid INTEGER NOT NULL, map_id INTEGER NOT NULL,
                    area_id INTEGER NOT NULL, entity_id INTEGER NOT NULL,
                    entity_state INTEGER NOT NULL,
                    PRIMARY KEY(uid, map_id, area_id, entity_id)
                );
                CREATE TABLE IF NOT EXISTS scdlc_avatars (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    level INTEGER NOT NULL, talents_json TEXT NOT NULL,
                    equip_talents_json TEXT NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS mail_states (
                    uid INTEGER NOT NULL, mail_id INTEGER NOT NULL,
                    is_read INTEGER NOT NULL, is_taken INTEGER NOT NULL,
                    is_deleted INTEGER NOT NULL,
                    PRIMARY KEY(uid, mail_id)
                );
                CREATE TABLE IF NOT EXISTS signin_state (
                    uid INTEGER PRIMARY KEY,
                    last_day TEXT NOT NULL,
                    sign_count INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS avatar_artifacts (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    artifact_id INTEGER NOT NULL, level INTEGER NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS warship_avatar (
                    uid INTEGER PRIMARY KEY,
                    first_avatar_id INTEGER NOT NULL,
                    second_avatar_id INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS dlc_avatars (
                    uid INTEGER NOT NULL, avatar_id INTEGER NOT NULL,
                    talents_json TEXT NOT NULL, equip_talents_json TEXT NOT NULL,
                    PRIMARY KEY(uid, avatar_id)
                );
                CREATE TABLE IF NOT EXISTS dlc_tower (
                    uid INTEGER PRIMARY KEY,
                    schedule_id INTEGER NOT NULL, progress INTEGER NOT NULL,
                    max_progress INTEGER NOT NULL, floor_scores_json TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS scdlc_tower (
                    uid INTEGER PRIMARY KEY,
                    schedule_id INTEGER NOT NULL, cur_floor INTEGER NOT NULL,
                    max_floor INTEGER NOT NULL, max_score INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS elf_progress (
                    uid INTEGER NOT NULL, elf_id INTEGER NOT NULL,
                    level INTEGER NOT NULL, exp INTEGER NOT NULL,
                    star INTEGER NOT NULL, skills_json TEXT NOT NULL,
                    PRIMARY KEY(uid, elf_id)
                );
                CREATE TABLE IF NOT EXISTS ow_endless_state (
                    uid INTEGER NOT NULL, endless_type INTEGER NOT NULL,
                    group_level INTEGER NOT NULL, finish_groups_json TEXT NOT NULL,
                    score INTEGER NOT NULL,
                    PRIMARY KEY(uid, endless_type)
                );
                CREATE TABLE IF NOT EXISTS ow_quests (
                    uid INTEGER NOT NULL, map_id INTEGER NOT NULL,
                    slots_json TEXT NOT NULL, refresh_left INTEGER NOT NULL,
                    PRIMARY KEY(uid, map_id)
                );
            """)
            created = db.execute(
                'INSERT OR IGNORE INTO players(uid, exp, hcoin, stamina) VALUES(?,?,?,?)',
                (self.uid, int(SAVE.user.get('Exp') or 0),
                 int(SAVE.user.get('Hcoin') or 0), int(SAVE.user.get('Stamina') or 0)),
            ).rowcount
            if created:
                db.executemany('INSERT INTO materials VALUES(?,?,?)', [
                    (self.uid, int(m.get('Id') or 0), int(m.get('Num') or 0))
                    for m in SAVE.materials() if int(m.get('Id') or 0) > 0
                ])
                for row in SAVE.table('ClientDatas'):
                    data = row.get('Data') or ''
                    if isinstance(data, dict):
                        data = data.get('$binary', '')
                    db.execute('INSERT OR REPLACE INTO client_data VALUES(?,?,?,?)',
                               (self.uid, int(row.get('Type') or 0),
                                int(row.get('ClientDataId') or 0),
                                base64.b64decode(data, validate=True)))
            db.execute('INSERT OR IGNORE INTO stamina_clock VALUES(?,?)', (self.uid, int(time.time())))
            db.executemany('INSERT OR IGNORE INTO avatar_progress VALUES(?,?,?,?)', [
                (self.uid, int(a['AvatarId']), int(a.get('Level') or 1), int(a.get('Exp') or 0))
                for a in SAVE.avatars() if int(a.get('AvatarId') or 0) > 0
            ])
            db.executemany('INSERT OR IGNORE INTO avatar_fragments VALUES(?,?,?)', [
                (self.uid, int(a['AvatarId']), int(a.get('Fragment') or 0))
                for a in SAVE.avatars() if int(a.get('AvatarId') or 0) > 0
            ])
            db.executemany('INSERT OR IGNORE INTO avatar_teams VALUES(?,?,?)', [
                (self.uid, int(t.get('StageType') or 0), json.dumps(t.get('AvatarIdLists') or []))
                for t in (SAVE.user.get('AvatarTeamList') or [])
            ])

    def _connect(self):
        db = sqlite3.connect(self.path, timeout=10)
        db.row_factory = sqlite3.Row
        return db

    STAMINA_LOCK = 168          # 体力锁定值（改这里就能换数值）
    HCOIN_LOCK = 5200           # 水晶锁定值（改这里就能换数值）
    TICKET_LOCK = 999           # 补给卡锁定值
    # 补给卡 id 段：MaterialData 里 1101~1115 的 ItemType 都是 gacha_item
    # （扩充 / 精准 / 人偶 / 服装 / 家园 这些补给卡），再往上的 id 表里没有，不要碰。
    TICKET_IDS = tuple(range(1101, 1116))

    def _lock_tickets(self, db):
        """补给卡锁定：1101~1115 恒为 TICKET_LOCK。

        与体力/水晶同一思路（下发前顶回），而不是去拦截各个消耗点 ——
        消耗散落在抽卡、商店、任务领奖等一堆地方，逐个改容易漏。
        """
        for mid in self.TICKET_IDS:
            db.execute('INSERT OR IGNORE INTO materials(uid,item_id,num) VALUES(?,?,?)',
                       (self.uid, mid, self.TICKET_LOCK))
            db.execute('UPDATE materials SET num=? WHERE uid=? AND item_id=?',
                       (self.TICKET_LOCK, self.uid, mid))

    def _lock_hcoin(self, db):
        """水晶锁定：扣费/奖励之后一律强制回到 HCOIN_LOCK，客户端永远看到同一个数。

        与 STAMINA_LOCK 同一思路（不增不减）。所有写 hcoin 的地方改完都调一次，
        避免数据库里漂移、也避免同一会话内多次操作后数值不一致。
        """
        db.execute('UPDATE players SET hcoin=? WHERE uid=?', (self.HCOIN_LOCK, self.uid))

    def _refresh_stamina(self, db, now: int):
        row = db.execute('SELECT exp,hcoin,stamina FROM players WHERE uid=?', (self.uid,)).fetchone()
        # 体力锁定：不回复、不扣减，恒为该值
        db.execute('UPDATE players SET stamina=? WHERE uid=?', (self.STAMINA_LOCK, self.uid))
        db.execute('UPDATE stamina_clock SET updated_at=? WHERE uid=?', (now, self.uid))
        # 水晶锁定：同样恒为 HCOIN_LOCK
        self._lock_hcoin(db)
        return {'exp': row['exp'], 'hcoin': self.HCOIN_LOCK, 'stamina': self.STAMINA_LOCK,
                'stamina_recover_left_time': STAMINA_RECOVER_SECONDS}

    def player(self, now: int | None = None):
        with closing(self._connect()) as db, db:
            db.execute('BEGIN IMMEDIATE')
            return self._refresh_stamina(db, int(time.time()) if now is None else int(now))

    def avatar_progress(self):
        with closing(self._connect()) as db:
            return {r['avatar_id']: (r['level'], r['exp']) for r in db.execute(
                'SELECT avatar_id,level,exp FROM avatar_progress WHERE uid=?', (self.uid,))}

    def avatar_fragments(self):
        with closing(self._connect()) as db:
            return {r['avatar_id']: r['num'] for r in db.execute(
                'SELECT avatar_id,num FROM avatar_fragments WHERE uid=?', (self.uid,))}

    def avatar_teams(self):
        with closing(self._connect()) as db:
            return [{'stage_type': r['stage_type'], 'avatar_id_list': json.loads(r['avatar_ids'])}
                    for r in db.execute('SELECT stage_type,avatar_ids FROM avatar_teams WHERE uid=? ORDER BY stage_type', (self.uid,))]

    def set_avatar_team(self, stage_type: int, avatar_ids: list[int]):
        with closing(self._connect()) as db, db:
            db.execute('INSERT OR REPLACE INTO avatar_teams VALUES(?,?,?)',
                       (self.uid, int(stage_type), json.dumps([int(i) for i in avatar_ids])))

    def materials(self):
        with closing(self._connect()) as db, db:
            self._lock_tickets(db)
            return [{'Id': row['item_id'], 'Num': row['num']} for row in
                    db.execute('SELECT item_id,num FROM materials WHERE uid=? ORDER BY item_id',
                               (self.uid,))]

    def get_client_data(self, typ: int, item_id: int):
        with closing(self._connect()) as db, db:
            row = db.execute('SELECT data FROM client_data WHERE uid=? AND type=? AND id=?',
                             (self.uid, typ, item_id)).fetchone()
            return bytes(row['data']) if row is not None else None

    def set_client_data(self, typ: int, item_id: int, data: bytes):
        with closing(self._connect()) as db, db:
            db.execute('INSERT OR REPLACE INTO client_data VALUES(?,?,?,?)',
                       (self.uid, typ, item_id, data))

    def finish_guides(self, ids: list[int]):
        with closing(self._connect()) as db, db:
            db.executemany('INSERT OR IGNORE INTO finished_guides VALUES(?,?)',
                           [(self.uid, int(i)) for i in ids])

    def finished_guides(self):
        with closing(self._connect()) as db, db:
            return [r['guide_id'] for r in db.execute(
                'SELECT guide_id FROM finished_guides WHERE uid=? ORDER BY guide_id', (self.uid,))]

    def stages(self):
        with closing(self._connect()) as db, db:
            return [{'id': r['stage_id'], 'progress': r['progress'],
                     'enter_times': r['enter_times'], 'is_done': bool(r['is_done']),
                     'challenge_index_list': json.loads(r['challenges'])} for r in db.execute(
                'SELECT * FROM stages WHERE uid=? ORDER BY stage_id', (self.uid,))]

    def begin_stage(self, stage_id: int, cost: int = 0, avatar_ids: list[int] | None = None,
                    now: int | None = None, material_id: int = 0, material_num: int = 0):
        with closing(self._connect()) as db, db:
            db.execute('BEGIN IMMEDIATE')
            now = int(time.time()) if now is None else int(now)
            player = self._refresh_stamina(db, now)
            if player['stamina'] < cost:
                return 4
            if material_num:
                held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                  (self.uid, material_id)).fetchone()
                if held is None or held['num'] < material_num:
                    return 40
            db.execute('INSERT OR REPLACE INTO active_stage VALUES(?,?)', (self.uid, stage_id))
            db.execute('DELETE FROM active_stage_avatars WHERE uid=?', (self.uid,))
            db.executemany('INSERT OR IGNORE INTO active_stage_avatars VALUES(?,?)',
                           [(self.uid, int(i)) for i in (avatar_ids or []) if int(i) > 0])
            db.execute('''INSERT INTO stages VALUES(?,?,0,1,0,'[]')
                          ON CONFLICT(uid,stage_id) DO UPDATE SET enter_times=enter_times+1''',
                       (self.uid, stage_id))
            return 0

    def end_stage(self, stage_id: int, status: int, progress: int,
                  challenges: list[int], drops: list[dict], scoin_reward: int = 0,
                  avatar_exp_reward: int = 0, rule: list | None = None, now: int | None = None):
        """Commit one matching run, awarding only a reported victory once."""
        with closing(self._connect()) as db, db:
            db.execute('BEGIN IMMEDIATE')
            active = db.execute('SELECT stage_id FROM active_stage WHERE uid=?', (self.uid,)).fetchone()
            if active is None or active['stage_id'] != stage_id:
                return None
            new_challenges = []
            if status == 1:
                row = db.execute('SELECT challenges,progress,is_done FROM stages WHERE uid=? AND stage_id=?',
                                 (self.uid, stage_id)).fetchone()
                cost, configured_scoin, configured_avatar_exp, chapter, stage_type, material_id, material_num, reward_ids = rule
                player = self._refresh_stamina(db, int(time.time()) if now is None else int(now))
                if player['stamina'] < cost or any(i < 0 or i >= len(reward_ids) for i in challenges):
                    return None
                if material_num:
                    held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                      (self.uid, material_id)).fetchone()
                    if held is None or held['num'] < material_num:
                        return None
                already_done = set(json.loads(row['challenges']))
                new_challenges = sorted(set(challenges) - already_done)
                done = sorted(already_done | set(challenges))
                rewards = []
                reward_exp = reward_hcoin = reward_stamina = reward_scoin = 0
                for index in new_challenges:
                    value = CHALLENGE_REWARDS.get(str(reward_ids[index]))
                    if value is None:
                        return None
                    exp, hcoin, stamina, reward_items = value
                    reward_exp += exp
                    reward_hcoin += hcoin
                    reward_stamina += stamina
                    reward = {'exp': exp, 'hcoin': hcoin, 'stamina': stamina, 'item_list': []}
                    for item_id, num, level in reward_items:
                        if item_id == 100:
                            reward_scoin += num
                            reward['scoin'] = reward.get('scoin', 0) + num
                        else:
                            reward['item_list'].append({'id': item_id, 'num': num, 'level': level})
                    rewards.append({'challenge_index': index, 'reward': reward})
                items = {}
                for drop in drops:
                    item_id, num = int(drop.get('item_id') or 0), int(drop.get('num') or 0)
                    if item_id <= 0 or num <= 0:
                        return None
                    items[item_id] = items.get(item_id, 0) + num
                for index in new_challenges:
                    for item_id, num, _level in CHALLENGE_REWARDS[str(reward_ids[index])][3]:
                        if item_id != 100:
                            items[item_id] = items.get(item_id, 0) + num
                for item_id, num in items.items():
                    key = str(item_id)
                    if key in DROP_CATALOG['avatar_fragments']:
                        avatar_id = DROP_CATALOG['avatar_fragments'][key]
                        held = db.execute('SELECT num FROM avatar_fragments WHERE uid=? AND avatar_id=?',
                                          (self.uid, avatar_id)).fetchone()
                        if held is None or held['num'] + num > 0xffffffff:
                            return None
                    elif key not in DROP_CATALOG['materials']:
                        return None
                    else:
                        held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                          (self.uid, item_id)).fetchone()
                        cap = DROP_CATALOG['materials'][key] or 0x7fffffff
                        if item_id != 100 and (held['num'] if held else 0) + num > cap:
                            return None
                player_exp_reward = cost * (10 if not row['is_done'] and chapter > 0 and stage_type in (1, 2) else 1)
                avatar_exp_reward = avatar_exp_reward or configured_avatar_exp
                coin_from_drops = items.get(100, 0)
                coins = max(configured_scoin, scoin_reward, coin_from_drops)
                held_coin = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=100', (self.uid,)).fetchone()
                if (held_coin['num'] if held_coin else 0) + coins + reward_scoin > (DROP_CATALOG['materials'].get('100') or 0x7fffffff):
                    return None
                db.execute('UPDATE players SET stamina=stamina-?+? WHERE uid=?', (cost, reward_stamina, self.uid))
                if material_num:
                    db.execute('UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                               (material_num, self.uid, material_id))
                db.execute('UPDATE stages SET is_done=1,progress=?,challenges=? WHERE uid=? AND stage_id=?',
                           (max(progress, row['progress']), json.dumps(done), self.uid, stage_id))
                db.execute('UPDATE players SET exp=MIN(exp+?,?),hcoin=hcoin+? WHERE uid=?',
                           (player_exp_reward + reward_exp, MAX_PLAYER_EXP, reward_hcoin, self.uid))
                if coins + reward_scoin > 0:
                    db.execute('''INSERT INTO materials VALUES(?,100,?)
                                  ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                               (self.uid, coins + reward_scoin))
                for item_id, num in items.items():
                    if str(item_id) in DROP_CATALOG['avatar_fragments']:
                        db.execute('UPDATE avatar_fragments SET num=num+? WHERE uid=? AND avatar_id=?',
                                   (num, self.uid, DROP_CATALOG['avatar_fragments'][str(item_id)]))
                    elif item_id != 100:
                        db.execute('''INSERT INTO materials VALUES(?,?,?)
                                      ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                                   (self.uid, item_id, num))
                if avatar_exp_reward > 0:
                    rows = db.execute('''SELECT a.avatar_id,a.level,a.exp FROM avatar_progress a
                                         JOIN active_stage_avatars t ON a.uid=t.uid AND a.avatar_id=t.avatar_id
                                         WHERE a.uid=?''', (self.uid,)).fetchall()
                    for a in rows:
                        level, exp = avatar_level(a['level'], a['exp'] + avatar_exp_reward)
                        db.execute('UPDATE avatar_progress SET level=?,exp=? WHERE uid=? AND avatar_id=?',
                                   (level, exp, self.uid, a['avatar_id']))
            db.execute('DELETE FROM active_stage WHERE uid=?', (self.uid,))
            db.execute('DELETE FROM active_stage_avatars WHERE uid=?', (self.uid,))
            return {'challenges': rewards if status == 1 else [],
                    'is_first_win': not bool(row['is_done']) if status == 1 else False,
                    'progress': max(progress, row['progress']) if status == 1 else 0,
                    'player_exp_reward': player_exp_reward if status == 1 else 0,
                    'avatar_exp_reward': avatar_exp_reward if status == 1 else 0,
                    'scoin_reward': coins if status == 1 else 0}

    def mission_takes(self) -> set[int]:
        with closing(self._connect()) as db:
            rows = db.execute('SELECT mission_id FROM mission_takes WHERE uid=?', (self.uid,)).fetchall()
            return {int(r[0]) for r in rows}

    def grant_mission_rewards(self, mission_ids: list[int], exp: int = 0, hcoin: int = 0,
                              stamina: int = 0, scoin: int = 0,
                              items: dict[int, int] | None = None) -> bool:
        """Atomically record claimed missions and credit supported currencies/materials/fragments."""
        items = dict(items or {})
        with closing(self._connect()) as db, db:
            for item_id, num in items.items():
                if num <= 0:
                    continue
                key = str(item_id)
                if key in DROP_CATALOG['avatar_fragments']:
                    avatar_id = DROP_CATALOG['avatar_fragments'][key]
                    held = db.execute('SELECT num FROM avatar_fragments WHERE uid=? AND avatar_id=?',
                                      (self.uid, avatar_id)).fetchone()
                    if held is None or held[0] + num > 0xffffffff:
                        return False
                elif key in DROP_CATALOG['materials']:
                    held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                      (self.uid, item_id)).fetchone()
                    cap = DROP_CATALOG['materials'][key] or 0x7fffffff
                    if item_id != 100 and (held[0] if held else 0) + num > cap:
                        return False
                else:
                    return False
            if scoin > 0:
                held_coin = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=100', (self.uid,)).fetchone()
                cap = DROP_CATALOG['materials'].get('100') or 0x7fffffff
                if (held_coin[0] if held_coin else 0) + scoin > cap:
                    return False
            db.execute('UPDATE players SET exp=MIN(exp+?,?),hcoin=hcoin+?,stamina=stamina+? WHERE uid=?',
                       (exp, MAX_PLAYER_EXP, hcoin, stamina, self.uid))
            if scoin > 0:
                db.execute('''INSERT INTO materials VALUES(?,100,?)
                              ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                           (self.uid, scoin))
            for item_id, num in items.items():
                if num <= 0:
                    continue
                if str(item_id) in DROP_CATALOG['avatar_fragments']:
                    db.execute('UPDATE avatar_fragments SET num=num+? WHERE uid=? AND avatar_id=?',
                               (num, self.uid, DROP_CATALOG['avatar_fragments'][str(item_id)]))
                elif item_id != 100:
                    db.execute('''INSERT INTO materials VALUES(?,?,?)
                                  ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                               (self.uid, item_id, num))
            db.executemany('INSERT OR IGNORE INTO mission_takes(uid, mission_id) VALUES(?,?)',
                           [(self.uid, int(mid)) for mid in mission_ids])
            return True

    def avatar_meta(self) -> dict[int, dict]:
        with closing(self._connect()) as db:
            rows = db.execute('''SELECT avatar_id, star, sub_star, dress_id, weapon_uid,
                                        stigmata_uid_1, stigmata_uid_2, stigmata_uid_3, skills_json
                                 FROM avatar_meta WHERE uid=?''', (self.uid,)).fetchall()
            return {
                int(r[0]): {
                    'star': int(r[1]), 'sub_star': int(r[2]), 'dress_id': int(r[3]),
                    'weapon_uid': int(r[4]), 'stigmata_uid_1': int(r[5]),
                    'stigmata_uid_2': int(r[6]), 'stigmata_uid_3': int(r[7]),
                    'skills': json.loads(r[8]),
                }
                for r in rows
            }

    def _seed_avatar_meta(self, db: sqlite3.Connection, avatar_id: int) -> dict | None:
        row = db.execute('''SELECT star, sub_star, dress_id, weapon_uid, stigmata_uid_1,
                                   stigmata_uid_2, stigmata_uid_3, skills_json
                            FROM avatar_meta WHERE uid=? AND avatar_id=?''',
                         (self.uid, avatar_id)).fetchone()
        if row is not None:
            return {
                'star': int(row[0]), 'sub_star': int(row[1]), 'dress_id': int(row[2]),
                'weapon_uid': int(row[3]), 'stigmata_uid_1': int(row[4]),
                'stigmata_uid_2': int(row[5]), 'stigmata_uid_3': int(row[6]),
                'skills': json.loads(row[7]),
            }
        seed = next((a for a in SAVE.avatars() if int(a.get('AvatarId') or 0) == avatar_id), None)
        if seed is None:
            owned = db.execute('SELECT star FROM owned_avatars WHERE uid=? AND avatar_id=?', (self.uid, avatar_id)).fetchone()
            if owned is None:
                return None
            seed = {'AvatarId': avatar_id, 'Star': int(owned[0])}
        skills = [
            {
                'skill_id': int(sk.get('SkillId') or 0),
                'sub_skill_list': [
                    {
                        'sub_skill_id': int(x.get('SubSkillId') or 0),
                        'level': int(x.get('Level') or 0),
                        **({'is_mask': bool(x['IsMask'])} if 'IsMask' in x else {}),
                    }
                    for x in (sk.get('SubSkillLists') or [])
                ],
            }
            for sk in (seed.get('SkillLists') or [])
        ]
        meta = {
            'star': int(seed.get('Star') or 4),
            'sub_star': int(seed.get('SubStar') or 0),
            'dress_id': int(seed.get('DressId') or 0),
            'weapon_uid': int(seed.get('WeaponUniqueId') or 0),
            'stigmata_uid_1': int(seed.get('StigmataUniqueId1') or 0),
            'stigmata_uid_2': int(seed.get('StigmataUniqueId2') or 0),
            'stigmata_uid_3': int(seed.get('StigmataUniqueId3') or 0),
            'skills': skills,
        }
        db.execute('''INSERT INTO avatar_meta(uid, avatar_id, star, sub_star, dress_id, weapon_uid,
                                              stigmata_uid_1, stigmata_uid_2, stigmata_uid_3, skills_json)
                      VALUES(?,?,?,?,?,?,?,?,?,?)''',
                   (self.uid, avatar_id, meta['star'], meta['sub_star'], meta['dress_id'],
                    meta['weapon_uid'], meta['stigmata_uid_1'], meta['stigmata_uid_2'],
                    meta['stigmata_uid_3'], json.dumps(meta['skills'])))
        return meta

    def update_avatar_meta(self, avatar_id: int, updater) -> bool:
        """Atomically read-modify-write an avatar's metadata row; returns False if missing/rejected."""
        with closing(self._connect()) as db, db:
            meta = self._seed_avatar_meta(db, int(avatar_id))
            if meta is None:
                return False
            if not updater(db, meta):
                return False
            db.execute('''UPDATE avatar_meta SET star=?, sub_star=?, dress_id=?, weapon_uid=?,
                                                 stigmata_uid_1=?, stigmata_uid_2=?, stigmata_uid_3=?,
                                                 skills_json=?
                          WHERE uid=? AND avatar_id=?''',
                       (meta['star'], meta['sub_star'], meta['dress_id'], meta['weapon_uid'],
                        meta['stigmata_uid_1'], meta['stigmata_uid_2'], meta['stigmata_uid_3'],
                        json.dumps(meta['skills']), self.uid, int(avatar_id)))
            return True

    def add_avatar_exp_by_material(self, avatar_id: int, material_id: int, num: int, exp_each: int) -> bool:
        if num <= 0:
            return False
        with closing(self._connect()) as db, db:
            av = db.execute('SELECT level, exp FROM avatar_progress WHERE uid=? AND avatar_id=?',
                            (self.uid, avatar_id)).fetchone()
            held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                              (self.uid, material_id)).fetchone()
            if av is None or held is None or held[0] < num:
                return False
            db.execute('UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                       (num, self.uid, material_id))
            level, exp = avatar_level(int(av[0]), int(av[1]) + exp_each * num)
            db.execute('UPDATE avatar_progress SET level=?, exp=? WHERE uid=? AND avatar_id=?',
                       (level, exp, self.uid, avatar_id))
            return True

    def equipment_progress(self) -> dict[tuple[int, int], tuple[int, int]]:
        with closing(self._connect()) as db:
            rows = db.execute('SELECT equip_type, unique_id, level, exp FROM equipment_progress WHERE uid=?',
                              (self.uid,)).fetchall()
            return {(int(r[0]), int(r[1])): (int(r[2]), int(r[3])) for r in rows}

    def power_up_equipment(self, equip_type: int, unique_id: int, base_lv: int, base_exp: int,
                           consume: dict[int, int], calc_fn) -> bool:
        with closing(self._connect()) as db, db:
            for mid, num in consume.items():
                if num <= 0:
                    return False
                held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                  (self.uid, mid)).fetchone()
                if held is None or held[0] < num:
                    return False
            row = db.execute('SELECT level, exp FROM equipment_progress WHERE uid=? AND equip_type=? AND unique_id=?',
                             (self.uid, equip_type, unique_id)).fetchone()
            cur_lv, cur_exp = (int(row[0]), int(row[1])) if row else (base_lv, base_exp)
            new_lv, new_exp = calc_fn(cur_lv, cur_exp)
            for mid, num in consume.items():
                db.execute('UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                           (num, self.uid, mid))
            db.execute('''INSERT INTO equipment_progress(uid, equip_type, unique_id, level, exp)
                          VALUES(?,?,?,?,?)
                          ON CONFLICT(uid, equip_type, unique_id) DO UPDATE SET
                          level=excluded.level, exp=excluded.exp''',
                       (self.uid, equip_type, unique_id, new_lv, new_exp))
            return True

    def exchange_stamina(self, hcoin_cost: int = 50, stamina_get: int = 60, now: int | None = None) -> int:
        now = int(time.time()) if now is None else int(now)
        with closing(self._connect()) as db, db:
            self._refresh_stamina(db, now)
            row = db.execute('SELECT exp, hcoin, stamina FROM players WHERE uid=?', (self.uid,)).fetchone()
            if row is None:
                return 1
            lv, _ = player_level(row[0])
            cap = PLAYER_STAMINA_LIMIT[lv - 1]
            if row[2] >= cap:
                return 2
            if row[1] < hcoin_cost:
                return 3
            db.execute('UPDATE players SET hcoin=hcoin-?, stamina=stamina+? WHERE uid=?',
                       (hcoin_cost, stamina_get, self.uid))
            self._lock_hcoin(db)
            return 0

    def custom_teams(self) -> list[dict]:
        with closing(self._connect()) as db:
            rows = db.execute('SELECT team_id, name, avatar_ids, elf_ids FROM custom_teams WHERE uid=? ORDER BY team_id',
                              (self.uid,)).fetchall()
            if not rows:
                return [
                    {
                        'team_id': int(t.get('TeamId') or 0),
                        'name': t.get('Name') or '',
                        'avatar_id_list': list(t.get('AvatarIdLists') or []),
                        'elf_id_list': list(t.get('ElfIdLists') or []),
                    }
                    for t in (SAVE.user.get('CustomAvatarTeamList') or [])
                ]
            return [
                {
                    'team_id': int(r[0]),
                    'name': r[1],
                    'avatar_id_list': json.loads(r[2]),
                    'elf_id_list': json.loads(r[3]),
                }
                for r in rows
            ]

    def update_custom_team(self, team_id: int, name: str, avatar_ids: list[int], elf_ids: list[int]) -> None:
        with closing(self._connect()) as db, db:
            existing = db.execute('SELECT COUNT(*) FROM custom_teams WHERE uid=?', (self.uid,)).fetchone()[0]
            if existing == 0:
                for t in (SAVE.user.get('CustomAvatarTeamList') or []):
                    db.execute('INSERT OR IGNORE INTO custom_teams(uid, team_id, name, avatar_ids, elf_ids) VALUES(?,?,?,?,?)',
                               (self.uid, int(t.get('TeamId') or 0), t.get('Name') or '',
                                json.dumps(t.get('AvatarIdLists') or []), json.dumps(t.get('ElfIdLists') or [])))
            db.execute('''INSERT INTO custom_teams(uid, team_id, name, avatar_ids, elf_ids) VALUES(?,?,?,?,?)
                          ON CONFLICT(uid, team_id) DO UPDATE SET
                          name=excluded.name, avatar_ids=excluded.avatar_ids, elf_ids=excluded.elf_ids''',
                       (self.uid, int(team_id), str(name),
                        json.dumps([int(x) for x in avatar_ids]), json.dumps([int(x) for x in elf_ids])))

    def player_prefs(self) -> dict:
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT frame_id, custom_head_id, pendant_id, self_desc FROM player_prefs WHERE uid=?',
                (self.uid,),
            ).fetchone()
            if row is None:
                return {
                    'frame_id': max(200001, int(SAVE.user.get('FrameId') or 200001)),
                    'custom_head_id': int(SAVE.user.get('CustomHeadId') or 0),
                    'pendant_id': int(SAVE.user.get('OnPhonePendantId') or 350005),
                    'self_desc': str(SAVE.user.get('SelfDesc') or ''),
                }
            return {
                'frame_id': int(row[0]),
                'custom_head_id': int(row[1]),
                'pendant_id': int(row[2]),
                'self_desc': row[3],
            }

    def set_player_pref(self, **kwargs) -> None:
        prefs = self.player_prefs()
        prefs.update(kwargs)
        with closing(self._connect()) as db, db:
            db.execute('''INSERT INTO player_prefs(uid, frame_id, custom_head_id, pendant_id, self_desc)
                          VALUES(?,?,?,?,?)
                          ON CONFLICT(uid) DO UPDATE SET
                          frame_id=excluded.frame_id, custom_head_id=excluded.custom_head_id,
                          pendant_id=excluded.pendant_id, self_desc=excluded.self_desc''',
                       (self.uid, int(prefs['frame_id']), int(prefs['custom_head_id']),
                        int(prefs['pendant_id']), str(prefs['self_desc'])))

    def wiki_takes(self) -> list[int]:
        with closing(self._connect()) as db:
            rows = db.execute('SELECT rating_id FROM wiki_takes WHERE uid=? ORDER BY rating_id',
                              (self.uid,)).fetchall()
            return [int(r[0]) for r in rows]

    def grant_wiki_reward(self, rating_id: int, exp: int = 0, hcoin: int = 0,
                          stamina: int = 0, scoin: int = 0,
                          items: dict[int, int] | None = None) -> int:
        """Return 0 on success, 2 if already taken, 1 on invalid/unsupported reward."""
        items = dict(items or {})
        with closing(self._connect()) as db, db:
            if db.execute('SELECT 1 FROM wiki_takes WHERE uid=? AND rating_id=?',
                          (self.uid, int(rating_id))).fetchone():
                return 2
            for item_id, num in items.items():
                if num <= 0:
                    continue
                key = str(item_id)
                if key in DROP_CATALOG['avatar_fragments']:
                    avatar_id = DROP_CATALOG['avatar_fragments'][key]
                    held = db.execute('SELECT num FROM avatar_fragments WHERE uid=? AND avatar_id=?',
                                      (self.uid, avatar_id)).fetchone()
                    if held is None:
                        return 1
                elif key not in DROP_CATALOG['materials']:
                    return 1
            db.execute('UPDATE players SET exp=MIN(exp+?,?),hcoin=hcoin+?,stamina=stamina+? WHERE uid=?',
                       (exp, MAX_PLAYER_EXP, hcoin, stamina, self.uid))
            if scoin > 0:
                db.execute('''INSERT INTO materials VALUES(?,100,?)
                              ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                           (self.uid, scoin))
            for item_id, num in items.items():
                if num <= 0:
                    continue
                if str(item_id) in DROP_CATALOG['avatar_fragments']:
                    db.execute('UPDATE avatar_fragments SET num=num+? WHERE uid=? AND avatar_id=?',
                               (num, self.uid, DROP_CATALOG['avatar_fragments'][str(item_id)]))
                elif item_id != 100:
                    db.execute('''INSERT INTO materials VALUES(?,?,?)
                                  ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                               (self.uid, item_id, num))
            db.execute('INSERT INTO wiki_takes(uid, rating_id) VALUES(?,?)', (self.uid, int(rating_id)))
            return 0

    def shop_purchase_count(self, shop_id: int, goods_id: int, cycle: str) -> int:
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT count FROM shop_purchases WHERE uid=? AND shop_id=? AND goods_id=? AND cycle=?',
                (self.uid, int(shop_id), int(goods_id), cycle),
            ).fetchone()
            return int(row[0]) if row else 0

    def shop_purchases_map(self, cycle: str) -> dict[tuple[int, int], int]:
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT shop_id, goods_id, count FROM shop_purchases WHERE uid=? AND cycle=?',
                (self.uid, cycle),
            ).fetchall()
            return {(int(r[0]), int(r[1])): int(r[2]) for r in rows}

    def buy_shop_goods(self, shop_id: int, goods_id: int, cycle: str, amount: int,
                       max_buy: int | None, hcoin_cost: int, scoin_cost: int,
                       cost_items: dict[int, int], gain_item_id: int, gain_num: int) -> tuple[int, int]:
        """Atomically buy shop goods. Returns (retcode, new_buy_times).
        retcode: 0=Succ, 1=Fail, 2=BuyTimesLack, 3=HcoinLack/MaterialLack.
        """
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT count FROM shop_purchases WHERE uid=? AND shop_id=? AND goods_id=? AND cycle=?',
                (self.uid, int(shop_id), int(goods_id), cycle),
            ).fetchone()
            cur_count = int(row[0]) if row else 0
            if max_buy is not None and cur_count + amount > max_buy:
                return 2, cur_count
            if hcoin_cost > 0:
                hc = db.execute('SELECT hcoin FROM players WHERE uid=?', (self.uid,)).fetchone()
                if hc is None or hc[0] < hcoin_cost:
                    return 3, cur_count
            total_mat_cost = dict(cost_items)
            if scoin_cost > 0:
                total_mat_cost[100] = total_mat_cost.get(100, 0) + scoin_cost
            for mid, need in total_mat_cost.items():
                if need <= 0:
                    continue
                held = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?',
                                  (self.uid, mid)).fetchone()
                if held is None or held[0] < need:
                    return 3, cur_count
            # Credit check before mutating
            gkey = str(gain_item_id)
            is_frag = gkey in DROP_CATALOG['avatar_fragments']
            if not is_frag and gkey not in DROP_CATALOG['materials']:
                return 1, cur_count
            if is_frag:
                aid = DROP_CATALOG['avatar_fragments'][gkey]
                held_f = db.execute('SELECT num FROM avatar_fragments WHERE uid=? AND avatar_id=?',
                                    (self.uid, aid)).fetchone()
                if held_f is None:
                    return 1, cur_count
            if hcoin_cost > 0:
                db.execute('UPDATE players SET hcoin=hcoin-? WHERE uid=?', (hcoin_cost, self.uid))
                self._lock_hcoin(db)
            for mid, need in total_mat_cost.items():
                if need > 0:
                    db.execute('UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                               (need, self.uid, mid))
            if is_frag:
                db.execute('UPDATE avatar_fragments SET num=num+? WHERE uid=? AND avatar_id=?',
                           (gain_num, self.uid, DROP_CATALOG['avatar_fragments'][gkey]))
            else:
                db.execute('''INSERT INTO materials VALUES(?,?,?)
                              ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                           (self.uid, gain_item_id, gain_num))
            new_count = cur_count + amount
            db.execute('''INSERT INTO shop_purchases(uid, shop_id, goods_id, cycle, count)
                          VALUES(?,?,?,?,?)
                          ON CONFLICT(uid, shop_id, goods_id, cycle) DO UPDATE SET count=excluded.count''',
                       (self.uid, int(shop_id), int(goods_id), cycle, new_count))
            return 0, new_count

    # --- Block 3: Gacha & Supply ---

    def owned_weapons(self) -> list[dict]:
        """Return gacha-acquired weapons stored in SQLite."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT unique_id, weapon_id, level, exp FROM owned_weapons WHERE uid=? ORDER BY unique_id',
                (self.uid,),
            ).fetchall()
        return [
            {'unique_id': int(r[0]), 'id': int(r[1]), 'level': int(r[2]), 'exp': int(r[3])}
            for r in rows
        ]

    def owned_stigmata(self) -> list[dict]:
        """Return gacha-acquired stigmata stored in SQLite."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT unique_id, stigmata_id, level, exp FROM owned_stigmata WHERE uid=? ORDER BY unique_id',
                (self.uid,),
            ).fetchall()
        return [
            {'unique_id': int(r[0]), 'id': int(r[1]), 'level': int(r[2]), 'exp': int(r[3])}
            for r in rows
        ]

    def owned_avatars(self) -> list[dict]:
        """Return gacha-unlocked avatars not originally in SAVE."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT avatar_id, star FROM owned_avatars WHERE uid=? ORDER BY avatar_id',
                (self.uid,),
            ).fetchall()
        return [{'avatar_id': int(r[0]), 'star': int(r[1])} for r in rows]

    def gacha_progress(self, gacha_type: int) -> dict:
        """Return pity/ex_energy/optional progress for a gacha_type."""
        with closing(self._connect()) as db:
            row = db.execute(
                '''SELECT guarantee_counter, up_guarantee_counter, ex_energy, ex_reward_taken, optional_sub_id
                   FROM gacha_progress WHERE uid=? AND gacha_type=?''',
                (self.uid, int(gacha_type)),
            ).fetchone()
        if row is None:
            return {
                'guarantee_counter': 0,
                'up_guarantee_counter': 0,
                'ex_energy': 0,
                'ex_reward_taken': 0,
                'optional_sub_id': 0,
            }
        return {
            'guarantee_counter': int(row[0]),
            'up_guarantee_counter': int(row[1]),
            'ex_energy': int(row[2]),
            'ex_reward_taken': int(row[3]),
            'optional_sub_id': int(row[4]),
        }

    def gacha_logs(self, gacha_type: int | None = None, limit: int = 50) -> list[dict]:
        """Return persisted gacha pull logs ordered newest first."""
        with closing(self._connect()) as db:
            if gacha_type is None:
                rows = db.execute(
                    '''SELECT gacha_type, created_at, item_id, level, num, is_rare
                       FROM gacha_logs WHERE uid=? ORDER BY id DESC LIMIT ?''',
                    (self.uid, int(limit)),
                ).fetchall()
            else:
                rows = db.execute(
                    '''SELECT gacha_type, created_at, item_id, level, num, is_rare
                       FROM gacha_logs WHERE uid=? AND gacha_type=? ORDER BY id DESC LIMIT ?''',
                    (self.uid, int(gacha_type), int(limit)),
                ).fetchall()
        return [
            {
                'gacha_type': int(r[0]),
                'time': int(r[1]),
                'item_id': int(r[2]),
                'level': int(r[3]),
                'num': int(r[4]),
                'is_rare': bool(r[5]),
            }
            for r in rows
        ]

    def buy_gacha_ticket(self, material_id: int, num: int, unit_hcoin: int) -> tuple[int, int]:
        """Buy gacha tickets with hcoin atomically. Returns (retcode, hcoin_cost)."""
        if num <= 0 or unit_hcoin <= 0:
            return 1, 0
        cost = int(num) * int(unit_hcoin)
        with closing(self._connect()) as db, db:
            row = db.execute('SELECT hcoin FROM players WHERE uid=?', (self.uid,)).fetchone()
            hcoin = int(row[0]) if row else 0
            if hcoin < cost:
                return 2, 0
            db.execute('UPDATE players SET hcoin=hcoin-? WHERE uid=?', (cost, self.uid))
            self._lock_hcoin(db)
            db.execute(
                '''INSERT INTO materials VALUES(?,?,?)
                   ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                (self.uid, int(material_id), int(num)),
            )
            return 0, cost

    def do_gacha(
        self,
        gacha_type: int,
        times: int,
        ticket_material_id: int,
        ticket_hcoin_cost: int,
        is_use_hcoin: bool,
        is_use_free_gacha: bool,
        resolved_pulls: list[dict],
        new_counter: int,
        new_up_counter: int,
        ex_id: int,
        now: int,
    ) -> tuple[int, list[dict], dict]:
        """Atomically charge cost, credit pulled items, update pity/ex_energy, and log pulls."""
        times = max(1, min(10, int(times)))
        with closing(self._connect()) as db, db:
            if is_use_hcoin:
                cost = times * int(ticket_hcoin_cost)
                row = db.execute('SELECT hcoin FROM players WHERE uid=?', (self.uid,)).fetchone()
                hcoin = int(row[0]) if row else 0
                if hcoin < cost:
                    return 2, [], self.gacha_progress(gacha_type)
                db.execute('UPDATE players SET hcoin=hcoin-? WHERE uid=?', (cost, self.uid))
                self._lock_hcoin(db)
            elif not is_use_free_gacha:
                row = db.execute(
                    'SELECT num FROM materials WHERE uid=? AND item_id=?',
                    (self.uid, int(ticket_material_id)),
                ).fetchone()
                held = int(row[0]) if row else 0
                if held < times:
                    return 3, [], self.gacha_progress(gacha_type)
                db.execute(
                    'UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                    (times, self.uid, int(ticket_material_id)),
                )

            max_w_save = max((int(w.get('UniqueId') or 0) for w in SAVE.weapons()), default=0)
            row_w = db.execute('SELECT COALESCE(MAX(unique_id), 0) FROM owned_weapons WHERE uid=?', (self.uid,)).fetchone()
            next_w_uid = max(max_w_save, int(row_w[0] or 0)) + 1

            max_s_save = max((int(s.get('UniqueId') or 0) for s in SAVE.stigmata()), default=0)
            row_s = db.execute('SELECT COALESCE(MAX(unique_id), 0) FROM owned_stigmata WHERE uid=?', (self.uid,)).fetchone()
            next_s_uid = max(max_s_save, int(row_s[0] or 0)) + 1

            save_avatar_ids = {int(a.get('AvatarId') or 0) for a in SAVE.avatars()}
            db_avatar_ids = {
                int(r[0]) for r in db.execute('SELECT avatar_id FROM owned_avatars WHERE uid=?', (self.uid,)).fetchall()
            }

            items_out: list[dict] = []
            for p in resolved_pulls:
                kind = p['kind']
                item_id = int(p['item_id'])
                num = int(p['num'])
                is_rare = bool(p['is_rare'])
                split_frag = 0

                if kind == 'weapon':
                    db.execute(
                        'INSERT INTO owned_weapons(uid, unique_id, weapon_id, level, exp) VALUES(?,?,?,?,?)',
                        (self.uid, next_w_uid, item_id, 1, 0),
                    )
                    next_w_uid += 1
                elif kind == 'stigmata':
                    db.execute(
                        'INSERT INTO owned_stigmata(uid, unique_id, stigmata_id, level, exp) VALUES(?,?,?,?,?)',
                        (self.uid, next_s_uid, item_id, 1, 0),
                    )
                    next_s_uid += 1
                elif kind == 'avatarcard':
                    aid = int(p.get('avatar_id') or 0)
                    if aid > 0:
                        if aid not in save_avatar_ids and aid not in db_avatar_ids:
                            db.execute(
                                'INSERT OR IGNORE INTO owned_avatars(uid, avatar_id, star) VALUES(?,?,?)',
                                (self.uid, aid, int(p.get('unlock_star') or 2)),
                            )
                            db_avatar_ids.add(aid)
                        else:
                            split_frag = 30 if int(p.get('unlock_star') or 2) >= 3 else 18
                            db.execute(
                                '''INSERT INTO avatar_fragments(uid, avatar_id, num) VALUES(?,?,?)
                                   ON CONFLICT(uid,avatar_id) DO UPDATE SET num=num+excluded.num''',
                                (self.uid, aid, split_frag),
                            )
                elif kind == 'avatarfragment':
                    f_aid = DROP_CATALOG['avatar_fragments'].get(str(item_id))
                    if f_aid is not None:
                        db.execute(
                            '''INSERT INTO avatar_fragments(uid, avatar_id, num) VALUES(?,?,?)
                               ON CONFLICT(uid,avatar_id) DO UPDATE SET num=num+excluded.num''',
                            (self.uid, int(f_aid), num),
                        )
                    else:
                        db.execute(
                            '''INSERT INTO materials VALUES(?,?,?)
                               ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                            (self.uid, item_id, num),
                        )
                else:
                    db.execute(
                        '''INSERT INTO materials VALUES(?,?,?)
                           ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                        (self.uid, item_id, num),
                    )

                item_entry = {
                    'item_id': item_id,
                    'level': 1,
                    'num': num,
                    'is_rare_drop': is_rare,
                }
                if split_frag > 0:
                    item_entry['split_fragment_num'] = split_frag
                items_out.append(item_entry)

                db.execute(
                    '''INSERT INTO gacha_logs(uid, gacha_type, created_at, item_id, level, num, is_rare)
                       VALUES(?,?,?,?,?,?,?)''',
                    (self.uid, int(gacha_type), int(now), item_id, 1, num, 1 if is_rare else 0),
                )

            cur = db.execute(
                '''SELECT ex_energy, ex_reward_taken, optional_sub_id
                   FROM gacha_progress WHERE uid=? AND gacha_type=?''',
                (self.uid, int(gacha_type)),
            ).fetchone()
            cur_energy = int(cur[0]) if cur else 0
            cur_taken = int(cur[1]) if cur else 0
            cur_opt = int(cur[2]) if cur else 0
            new_energy = cur_energy + (len(items_out) if ex_id != 0 else 0)

            db.execute(
                '''INSERT INTO gacha_progress(
                       uid, gacha_type, guarantee_counter, up_guarantee_counter,
                       ex_energy, ex_reward_taken, optional_sub_id
                   ) VALUES(?,?,?,?,?,?,?)
                   ON CONFLICT(uid, gacha_type) DO UPDATE SET
                       guarantee_counter=excluded.guarantee_counter,
                       up_guarantee_counter=excluded.up_guarantee_counter,
                       ex_energy=excluded.ex_energy''',
                (self.uid, int(gacha_type), int(new_counter), int(new_up_counter),
                 new_energy, cur_taken, cur_opt),
            )

            prog = {
                'guarantee_counter': int(new_counter),
                'up_guarantee_counter': int(new_up_counter),
                'ex_energy': new_energy,
                'ex_reward_taken': cur_taken,
                'optional_sub_id': cur_opt,
            }
            return 0, items_out, prog

    def take_gacha_ex_reward(self, gacha_type: int, need_times: int, item_id: int, item_num: int) -> int:
        """Claim milestone ex reward for a gacha banner."""
        with closing(self._connect()) as db, db:
            cur = db.execute(
                '''SELECT guarantee_counter, up_guarantee_counter, ex_energy, ex_reward_taken, optional_sub_id
                   FROM gacha_progress WHERE uid=? AND gacha_type=?''',
                (self.uid, int(gacha_type)),
            ).fetchone()
            ex_energy = int(cur[2]) if cur else 0
            taken = int(cur[3]) if cur else 0
            if taken >= need_times or ex_energy < need_times:
                return 1
            if item_id > 0 and item_num > 0:
                db.execute(
                    '''INSERT INTO materials VALUES(?,?,?)
                       ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                    (self.uid, int(item_id), int(item_num)),
                )
            db.execute(
                '''INSERT INTO gacha_progress(
                       uid, gacha_type, guarantee_counter, up_guarantee_counter,
                       ex_energy, ex_reward_taken, optional_sub_id
                   ) VALUES(?,?,?,?,?,?,?)
                   ON CONFLICT(uid, gacha_type) DO UPDATE SET ex_reward_taken=excluded.ex_reward_taken''',
                (
                    self.uid,
                    int(gacha_type),
                    int(cur[0]) if cur else 0,
                    int(cur[1]) if cur else 0,
                    ex_energy,
                    int(need_times),
                    int(cur[4]) if cur else 0,
                ),
            )
            return 0

    def choose_optional_gacha(self, gacha_type: int, sub_gacha_id: int) -> None:
        """Persist selected optional gacha sub-pool ID."""
        with closing(self._connect()) as db, db:
            cur = db.execute(
                '''SELECT guarantee_counter, up_guarantee_counter, ex_energy, ex_reward_taken
                   FROM gacha_progress WHERE uid=? AND gacha_type=?''',
                (self.uid, int(gacha_type)),
            ).fetchone()
            db.execute(
                '''INSERT INTO gacha_progress(
                       uid, gacha_type, guarantee_counter, up_guarantee_counter,
                       ex_energy, ex_reward_taken, optional_sub_id
                   ) VALUES(?,?,?,?,?,?,?)
                   ON CONFLICT(uid, gacha_type) DO UPDATE SET optional_sub_id=excluded.optional_sub_id''',
                (
                    self.uid,
                    int(gacha_type),
                    int(cur[0]) if cur else 0,
                    int(cur[1]) if cur else 0,
                    int(cur[2]) if cur else 0,
                    int(cur[3]) if cur else 0,
                    int(sub_gacha_id),
                ),
            )

    # --- Block 4: ExBoss, GodWar & UltraEndless ---

    def endless_prefs(self) -> dict:
        """Return selected endless type and ultra group level (defaults: 2=Openworld, 8=Redlotus)."""
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT selected_type, group_level FROM endless_prefs WHERE uid=?',
                (self.uid,),
            ).fetchone()
        if row is None:
            return {'selected_type': 2, 'group_level': 8}
        return {'selected_type': int(row[0]), 'group_level': int(row[1])}

    def set_endless_type(self, selected_type: int) -> None:
        """Persist selected endless type."""
        with closing(self._connect()) as db, db:
            cur = db.execute(
                'SELECT group_level FROM endless_prefs WHERE uid=?',
                (self.uid,),
            ).fetchone()
            glv = int(cur[0]) if cur else 8
            db.execute(
                '''INSERT INTO endless_prefs(uid, selected_type, group_level) VALUES(?,?,?)
                   ON CONFLICT(uid) DO UPDATE SET selected_type=excluded.selected_type''',
                (self.uid, int(selected_type), glv),
            )

    def ultra_scores(self, schedule_id: int) -> dict[tuple[int, int], int]:
        """Return {(site_id, floor): max_score} for the given ultra endless schedule."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT site_id, floor, max_score FROM ultra_endless_scores WHERE uid=? AND schedule_id=?',
                (self.uid, int(schedule_id)),
            ).fetchall()
        return {(int(r[0]), int(r[1])): int(r[2]) for r in rows}

    def report_ultra_floor(self, schedule_id: int, site_id: int, floor: int, score: int) -> bool:
        """Record floor score if it beats the current max; returns True if updated."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                '''SELECT max_score FROM ultra_endless_scores
                   WHERE uid=? AND schedule_id=? AND site_id=? AND floor=?''',
                (self.uid, int(schedule_id), int(site_id), int(floor)),
            ).fetchone()
            prev = int(row[0]) if row else 0
            if int(score) <= prev:
                return False
            db.execute(
                '''INSERT INTO ultra_endless_scores(uid, schedule_id, site_id, floor, max_score)
                   VALUES(?,?,?,?,?)
                   ON CONFLICT(uid, schedule_id, site_id, floor) DO UPDATE SET max_score=excluded.max_score''',
                (self.uid, int(schedule_id), int(site_id), int(floor), int(score)),
            )
            return True

    def sanctuary_meta(self) -> dict:
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS sanctuary_meta(uid INTEGER PRIMARY KEY, data TEXT NOT NULL)')
            row = db.execute('SELECT data FROM sanctuary_meta WHERE uid=?', (self.uid,)).fetchone()
        if not row:
            return {}
        try:
            return json.loads(row[0]) or {}
        except json.JSONDecodeError:
            return {}

    def set_sanctuary_meta(self, data: dict) -> None:
        with closing(self._connect()) as db, db:
            db.execute('CREATE TABLE IF NOT EXISTS sanctuary_meta(uid INTEGER PRIMARY KEY, data TEXT NOT NULL)')
            db.execute('''INSERT INTO sanctuary_meta(uid, data) VALUES(?,?)
                          ON CONFLICT(uid) DO UPDATE SET data=excluded.data''',
                       (self.uid, json.dumps(data, ensure_ascii=False)))

    def ultra_meta(self) -> dict:
        """超弦空间的周期/杯数/结算等状态（整块 JSON）。"""
        with closing(self._connect()) as db:
            db.execute('CREATE TABLE IF NOT EXISTS ultra_meta(uid INTEGER PRIMARY KEY, data TEXT NOT NULL)')
            row = db.execute('SELECT data FROM ultra_meta WHERE uid=?', (self.uid,)).fetchone()
        if not row:
            return {}
        try:
            return json.loads(row[0]) or {}
        except json.JSONDecodeError:
            return {}

    def set_ultra_meta(self, data: dict) -> None:
        with closing(self._connect()) as db, db:
            db.execute('CREATE TABLE IF NOT EXISTS ultra_meta(uid INTEGER PRIMARY KEY, data TEXT NOT NULL)')
            db.execute('''INSERT INTO ultra_meta(uid, data) VALUES(?,?)
                          ON CONFLICT(uid) DO UPDATE SET data=excluded.data''',
                       (self.uid, json.dumps(data, ensure_ascii=False)))

    def clear_ultra_scores(self, schedule_id: int) -> None:
        with closing(self._connect()) as db, db:
            db.execute('DELETE FROM ultra_endless_scores WHERE uid=? AND schedule_id=?',
                       (self.uid, int(schedule_id)))

    def grant_ultra_reward(self, reward_id: int) -> dict | None:
        """按 PC RewardData 超弦子表发奖，返回可回给客户端的 RewardData；未知 RewardId 返回 None。"""
        row = ULTRA_REWARD_TABLE.get(str(int(reward_id))) or REWARD_CATALOG.get(str(int(reward_id)))
        if not row:
            return None
        raw_items = row.get('items') or []
        if len(raw_items) == 2 and isinstance(raw_items[0], int):
            items = [(int(raw_items[0]), int(raw_items[1]))]
        else:
            items = [(int(i[0]), int(i[2] if len(i) >= 3 else 1)) for i in raw_items
                     if int(i[0]) and int(i[2] if len(i) >= 3 else 1) > 0]
        exp, hcoin, stamina = int(row.get('exp') or 0), int(row.get('hcoin') or 0), int(row.get('stamina') or 0)
        scoin = int(row.get('scoin') or 0)
        with closing(self._connect()) as db, db:
            db.execute('UPDATE players SET exp=MIN(exp+?,?),hcoin=hcoin+?,stamina=stamina+? WHERE uid=?',
                       (exp, MAX_PLAYER_EXP, hcoin, stamina, self.uid))
            if scoin > 0:
                db.execute('''INSERT INTO materials VALUES(?,100,?)
                              ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                           (self.uid, scoin))
            for item_id, num in items:
                db.execute('''INSERT INTO materials VALUES(?,?,?)
                              ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                           (self.uid, item_id, num))
        return {'exp': exp, 'hcoin': hcoin, 'scoin': scoin, 'stamina': stamina,
                'item_list': [{'id': i, 'level': 0, 'num': n} for i, n in items]}

    def ex_boss_summary(self, schedule_id: int) -> tuple[int, dict[int, int]]:
        """Return (total_enter_times, {boss_id: best_score}) for ExBoss."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT boss_id, best_score, enter_times FROM ex_boss_progress WHERE uid=? AND schedule_id=?',
                (self.uid, int(schedule_id)),
            ).fetchall()
        total_enters = sum(int(r[2]) for r in rows)
        scores = {int(r[0]): int(r[1]) for r in rows}
        return total_enters, scores

    def record_ex_boss_end(self, schedule_id: int, boss_id: int, score: int) -> None:
        """Increment enter_times and update best_score for an ExBoss boss."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                '''SELECT best_score, enter_times FROM ex_boss_progress
                   WHERE uid=? AND schedule_id=? AND boss_id=?''',
                (self.uid, int(schedule_id), int(boss_id)),
            ).fetchone()
            best = max(int(row[0]) if row else 0, int(score))
            enters = (int(row[1]) if row else 0) + 1
            db.execute(
                '''INSERT INTO ex_boss_progress(uid, schedule_id, boss_id, best_score, enter_times)
                   VALUES(?,?,?,?,?)
                   ON CONFLICT(uid, schedule_id, boss_id) DO UPDATE SET
                       best_score=excluded.best_score,
                       enter_times=excluded.enter_times''',
                (self.uid, int(schedule_id), int(boss_id), best, enters),
            )

    # --- Block 5: DailyGameplay, MaterialConsumption & Dorm ---

    @staticmethod
    def _daily_day_week(now: int) -> tuple[int, int]:
        day = (int(now) + 14400) // 86400
        week = (day + 3) // 7
        return day, week

    def daily_state(self, now: int) -> dict:
        """Return daily mission/duty state, rolling over at 04:00 UTC-4 (matching server-v2)."""
        day, week = self._daily_day_week(now)
        with closing(self._connect()) as db, db:
            row = db.execute(
                '''SELECT day_id, week_id, daily_exp, weekly_exp, progress_json, claimed_json, duty_claimed_json
                   FROM daily_state WHERE uid=?''',
                (self.uid,),
            ).fetchone()
            if row is None:
                st = {
                    'day_id': day,
                    'week_id': week,
                    'daily_exp': 0,
                    'weekly_exp': 0,
                    'progress': {},
                    'claimed': [],
                    'duty_claimed': [],
                }
                db.execute(
                    'INSERT INTO daily_state VALUES(?,?,?,?,?,?,?,?)',
                    (self.uid, day, week, 0, 0, '{}', '[]', '[]'),
                )
                return st
            s_day, s_week, d_exp, w_exp = int(row[0]), int(row[1]), int(row[2]), int(row[3])
            prog = json.loads(row[4])
            claimed = json.loads(row[5])
            duty_claimed = json.loads(row[6])
            changed = False
            if day > s_day:
                s_day = day
                d_exp = 0
                prog = {}
                claimed = []
                duty_claimed = []
                changed = True
            if week > s_week:
                s_week = week
                w_exp = 0
                changed = True
            if changed:
                db.execute(
                    '''UPDATE daily_state SET day_id=?, week_id=?, daily_exp=?, weekly_exp=?,
                       progress_json=?, claimed_json=?, duty_claimed_json=? WHERE uid=?''',
                    (s_day, s_week, d_exp, w_exp, json.dumps(prog), json.dumps(claimed), json.dumps(duty_claimed), self.uid),
                )
            return {
                'day_id': s_day,
                'week_id': s_week,
                'daily_exp': d_exp,
                'weekly_exp': w_exp,
                'progress': {int(k): int(v) for k, v in prog.items()},
                'claimed': [int(x) for x in claimed],
                'duty_claimed': [int(x) for x in duty_claimed],
            }

    def add_daily_progress(self, way: int, para: int, add: int, missions: list[dict], now: int) -> tuple[bool, dict]:
        """Increment daily mission progress matching (way, para)."""
        st = self.daily_state(now)
        matched = [
            m for m in missions
            if int(m['finish_way']) == int(way) and int(m['finish_para_int']) in (int(para), 0)
        ]
        if not matched:
            return False, st
        prog = st['progress']
        for m in matched:
            mid = int(m['id'])
            cap = max(1, int(m['total_progress']))
            prog[mid] = min(cap, prog.get(mid, 0) + int(add))
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE daily_state SET progress_json=? WHERE uid=?',
                (json.dumps({str(k): v for k, v in prog.items()}), self.uid),
            )
        st['progress'] = prog
        return True, st

    def claim_daily_missions(self, mission_ids: list[int], duty_add: int, now: int) -> dict:
        """Mark daily missions claimed and credit daily/weekly duty points."""
        st = self.daily_state(now)
        claimed = list(st['claimed'])
        for mid in mission_ids:
            if mid not in claimed:
                claimed.append(mid)
        d_exp = st['daily_exp'] + int(duty_add)
        w_add = min(int(duty_add), max(0, 10000 - st['weekly_exp']))
        w_exp = st['weekly_exp'] + w_add
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE daily_state SET daily_exp=?, weekly_exp=?, claimed_json=? WHERE uid=?',
                (d_exp, w_exp, json.dumps(claimed), self.uid),
            )
        st['daily_exp'] = d_exp
        st['weekly_exp'] = w_exp
        st['claimed'] = claimed
        return st

    def claim_daily_duty(self, duty_ids: list[int], now: int) -> dict:
        """Record claimed daily duty chest IDs."""
        st = self.daily_state(now)
        duty_claimed = list(st['duty_claimed'])
        for did in duty_ids:
            if did not in duty_claimed:
                duty_claimed.append(did)
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE daily_state SET duty_claimed_json=? WHERE uid=?',
                (json.dumps(duty_claimed), self.uid),
            )
        st['duty_claimed'] = duty_claimed
        return st

    def use_material_gift(
        self,
        material_id: int,
        num: int,
        exp_add: int,
        hcoin_add: int,
        stamina_add: int,
        items: list[tuple[int, int]],
        frag_avatar_id: int | None = None,
        frag_amount: int = 0,
    ) -> int:
        """Atomically consume material_id * num and grant gift rewards."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT num FROM materials WHERE uid=? AND item_id=?',
                (self.uid, int(material_id)),
            ).fetchone()
            held = int(row[0]) if row else 0
            if held < int(num):
                return 2  # MaterialLack
            db.execute(
                'UPDATE materials SET num=num-? WHERE uid=? AND item_id=?',
                (int(num), self.uid, int(material_id)),
            )
            if exp_add > 0 or hcoin_add > 0 or stamina_add > 0:
                db.execute(
                    'UPDATE players SET exp=exp+?, hcoin=hcoin+?, stamina=stamina+? WHERE uid=?',
                    (int(exp_add), int(hcoin_add), int(stamina_add), self.uid),
                )
            for iid, inum in items:
                if iid <= 0 or inum <= 0:
                    continue
                if str(iid) in DROP_CATALOG['avatar_fragments']:
                    aid = int(DROP_CATALOG['avatar_fragments'][str(iid)])
                    db.execute(
                        '''INSERT INTO avatar_fragments(uid, avatar_id, num) VALUES(?,?,?)
                           ON CONFLICT(uid,avatar_id) DO UPDATE SET num=num+excluded.num''',
                        (self.uid, aid, int(inum)),
                    )
                else:
                    db.execute(
                        '''INSERT INTO materials VALUES(?,?,?)
                           ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                        (self.uid, int(iid), int(inum)),
                    )
            if frag_avatar_id is not None and frag_amount > 0:
                db.execute(
                    '''INSERT INTO avatar_fragments(uid, avatar_id, num) VALUES(?,?,?)
                       ON CONFLICT(uid,avatar_id) DO UPDATE SET num=num+excluded.num''',
                    (self.uid, int(frag_avatar_id), int(frag_amount)),
                )
            return 0

    def dorm_state(self) -> dict:
        """Load persisted dorm state, seeding from SAVE.table('Dorms') on first access."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                '''SELECT houses_json, depot_json, unlock_furniture_json, unlock_avatars_json,
                          finish_talks_json, facility_json, show_house, show_room, visit_avatar
                   FROM dorm_state WHERE uid=?''',
                (self.uid,),
            ).fetchone()
            if row is not None:
                return {
                    'houses': json.loads(row[0]),
                    'depot': {int(k): int(v) for k, v in json.loads(row[1]).items()},
                    'unlock_furniture': json.loads(row[2]),
                    'unlock_avatars': json.loads(row[3]),
                    'finish_talks': json.loads(row[4]),
                    'facility': json.loads(row[5]),
                    'show_house': int(row[6]),
                    'show_room': int(row[7]),
                    'visit_avatar': int(row[8]),
                }
            dorms = SAVE.table('Dorms')
            d0 = dorms[0] if dorms else {}
            houses = d0.get('HouseLists') or []
            depot = {
                str(int(f.get('Id') or 0)): int(f.get('Num') or 0)
                for f in (d0.get('DepotFurnitureLists') or [])
                if int(f.get('Id') or 0) > 0
            }
            unlock_furn = [int(x) for x in (d0.get('UnlockFurnitureIdLists') or [])]
            unlock_av = [int(x) for x in (d0.get('UnlockAvatarLists') or [])]
            talks = [int(x) for x in (d0.get('FinishTalkPlotIdLists') or [])]
            fac = d0.get('FacilityData') or {}
            show_h = int(d0.get('ShowHouse') or 1)
            show_r = int(d0.get('ShowRoom') or 1)
            visit_av = int(d0.get('VisitAvatar') or 101)
            db.execute(
                'INSERT INTO dorm_state VALUES(?,?,?,?,?,?,?,?,?,?)',
                (
                    self.uid,
                    json.dumps(houses),
                    json.dumps(depot),
                    json.dumps(unlock_furn),
                    json.dumps(unlock_av),
                    json.dumps(talks),
                    json.dumps(fac),
                    show_h,
                    show_r,
                    visit_av,
                ),
            )
            return {
                'houses': houses,
                'depot': {int(k): int(v) for k, v in depot.items()},
                'unlock_furniture': unlock_furn,
                'unlock_avatars': unlock_av,
                'finish_talks': talks,
                'facility': fac,
                'show_house': show_h,
                'show_room': show_r,
                'visit_avatar': visit_av,
            }

    def save_dorm_state(self, data: dict) -> None:
        """Persist updated dorm state."""
        with closing(self._connect()) as db, db:
            db.execute(
                '''UPDATE dorm_state SET houses_json=?, depot_json=?, unlock_furniture_json=?,
                   unlock_avatars_json=?, finish_talks_json=?, facility_json=?,
                   show_house=?, show_room=?, visit_avatar=? WHERE uid=?''',
                (
                    json.dumps(data['houses']),
                    json.dumps({str(k): v for k, v in data['depot'].items()}),
                    json.dumps(data['unlock_furniture']),
                    json.dumps(data['unlock_avatars']),
                    json.dumps(data['finish_talks']),
                    json.dumps(data['facility']),
                    int(data['show_house']),
                    int(data['show_room']),
                    int(data['visit_avatar']),
                    self.uid,
                ),
            )

    def buy_furniture(self, items: list[tuple[int, int]], hcoin_cost: int, mat_costs: dict[int, int]) -> int:
        """Atomically charge hcoin/materials and add furniture to dorm depot."""
        st = self.dorm_state()
        with closing(self._connect()) as db, db:
            if hcoin_cost > 0:
                row = db.execute('SELECT hcoin FROM players WHERE uid=?', (self.uid,)).fetchone()
                if (int(row[0]) if row else 0) < hcoin_cost:
                    return 4  # HcoinLack
            for mid, need in mat_costs.items():
                if need <= 0:
                    continue
                row = db.execute('SELECT num FROM materials WHERE uid=? AND item_id=?', (self.uid, mid)).fetchone()
                if (int(row[0]) if row else 0) < need:
                    return 5  # MaterialLack
            if hcoin_cost > 0:
                db.execute('UPDATE players SET hcoin=hcoin-? WHERE uid=?', (hcoin_cost, self.uid))
                self._lock_hcoin(db)
            for mid, need in mat_costs.items():
                if need > 0:
                    db.execute('UPDATE materials SET num=num-? WHERE uid=? AND item_id=?', (need, self.uid, mid))
        for fid, num in items:
            st['depot'][fid] = st['depot'].get(fid, 0) + int(num)
        self.save_dorm_state(st)
        return 0

    # --- Block 6: GrandKey, StigmataRune, LoginActivity & Profile ---

    def grand_keys(self, key_ids: list[int]) -> list[dict]:
        """Return all GrandKey records, auto-seeding unlocked keys from catalog."""
        with closing(self._connect()) as db, db:
            rows = {
                int(r[0]): {
                    'id': int(r[0]),
                    'level': int(r[1]),
                    'breach_level': int(r[2]),
                    'skill_id': int(r[3]),
                    'end_time': int(r[4]),
                }
                for r in db.execute(
                    'SELECT key_id, level, breach_level, skill_id, end_time FROM grand_keys WHERE uid=?',
                    (self.uid,),
                ).fetchall()
            }
            for kid in key_ids:
                if kid not in rows:
                    db.execute(
                        'INSERT OR IGNORE INTO grand_keys VALUES(?,?,?,?,?,?)',
                        (self.uid, int(kid), 1, 0, 0, 0),
                    )
                    rows[kid] = {'id': int(kid), 'level': 1, 'breach_level': 0, 'skill_id': 0, 'end_time': 0}
        return [rows[k] for k in sorted(rows)]

    def update_grand_key(self, key_id: int, *, level: int | None = None, breach_level: int | None = None,
                         skill_id: int | None = None, end_time: int | None = None) -> dict:
        """Update fields of a GrandKey and return the updated row."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT level, breach_level, skill_id, end_time FROM grand_keys WHERE uid=? AND key_id=?',
                (self.uid, int(key_id)),
            ).fetchone()
            lv = int(row[0]) if row else 1
            br = int(row[1]) if row else 0
            sk = int(row[2]) if row else 0
            et = int(row[3]) if row else 0
            if level is not None:
                lv = int(level)
            if breach_level is not None:
                br = int(breach_level)
            if skill_id is not None:
                sk = int(skill_id)
            if end_time is not None:
                et = int(end_time)
            db.execute(
                '''INSERT INTO grand_keys(uid, key_id, level, breach_level, skill_id, end_time)
                   VALUES(?,?,?,?,?,?)
                   ON CONFLICT(uid, key_id) DO UPDATE SET
                       level=excluded.level, breach_level=excluded.breach_level,
                       skill_id=excluded.skill_id, end_time=excluded.end_time''',
                (self.uid, int(key_id), lv, br, sk, et),
            )
        return {'id': int(key_id), 'level': lv, 'breach_level': br, 'skill_id': sk, 'end_time': et}

    def stigmata_runes(self) -> dict[int, dict]:
        """Return {unique_id: {slot_num, runes, wait_runes}}."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT unique_id, slot_num, runes_json, wait_runes_json FROM stigmata_runes WHERE uid=?',
                (self.uid,),
            ).fetchall()
        return {
            int(r[0]): {
                'slot_num': int(r[1]),
                'runes': json.loads(r[2]),
                'wait_runes': json.loads(r[3]),
            }
            for r in rows
        }

    def save_stigmata_rune_roll(self, unique_id: int, slot_num: int, wait_runes: list[dict]) -> None:
        """Persist pending stigmata rune roll."""
        cur = self.stigmata_runes().get(int(unique_id), {'runes': []})
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO stigmata_runes(uid, unique_id, slot_num, runes_json, wait_runes_json)
                   VALUES(?,?,?,?,?)
                   ON CONFLICT(uid, unique_id) DO UPDATE SET
                       slot_num=excluded.slot_num, wait_runes_json=excluded.wait_runes_json''',
                (self.uid, int(unique_id), int(slot_num), json.dumps(cur['runes']), json.dumps(wait_runes)),
            )

    def select_stigmata_rune(self, unique_id: int, is_select: bool) -> None:
        """Apply or discard pending stigmata runes."""
        cur = self.stigmata_runes().get(int(unique_id))
        if cur is None:
            return
        new_runes = cur['wait_runes'] if (is_select and cur['wait_runes']) else cur['runes']
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE stigmata_runes SET runes_json=?, wait_runes_json=? WHERE uid=? AND unique_id=?',
                (json.dumps(new_runes), '[]', self.uid, int(unique_id)),
            )

    def login_activity_takes(self, activity_id: int, reward_type: int = 0) -> list[int]:
        """Return list of claimed day indices for a login activity."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT take_days FROM login_activity_takes WHERE uid=? AND activity_id=? AND reward_type=? ORDER BY take_days',
                (self.uid, int(activity_id), int(reward_type)),
            ).fetchall()
        return [int(r[0]) for r in rows]

    def take_login_activity(self, activity_id: int, take_days: int, reward_type: int = 0) -> bool:
        """Record claimed login activity day; returns False if already claimed."""
        with closing(self._connect()) as db, db:
            cur = db.execute(
                '''INSERT OR IGNORE INTO login_activity_takes(uid, activity_id, take_days, reward_type)
                   VALUES(?,?,?,?)''',
                (self.uid, int(activity_id), int(take_days), int(reward_type)),
            )
            return cur.rowcount > 0

    def profile_prefs(self) -> dict:
        """Return nickname/birthday/assistant_avatar_id overrides."""
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT nickname, birthday, assistant_avatar_id FROM profile_prefs WHERE uid=?',
                (self.uid,),
            ).fetchone()
        if row is None:
            return {'nickname': '', 'birthday': 0, 'assistant_avatar_id': 0}
        return {'nickname': str(row[0]), 'birthday': int(row[1]), 'assistant_avatar_id': int(row[2])}

    def update_profile_prefs(self, *, nickname: str | None = None, birthday: int | None = None,
                             assistant_avatar_id: int | None = None) -> dict:
        """Persist profile overrides."""
        cur = self.profile_prefs()
        if nickname is not None:
            cur['nickname'] = str(nickname)
        if birthday is not None:
            cur['birthday'] = int(birthday)
        if assistant_avatar_id is not None:
            cur['assistant_avatar_id'] = int(assistant_avatar_id)
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO profile_prefs(uid, nickname, birthday, assistant_avatar_id)
                   VALUES(?,?,?,?)
                   ON CONFLICT(uid) DO UPDATE SET
                       nickname=excluded.nickname, birthday=excluded.birthday,
                       assistant_avatar_id=excluded.assistant_avatar_id''',
                (self.uid, cur['nickname'], cur['birthday'], cur['assistant_avatar_id']),
            )
        return cur

    def on_medal_id(self) -> int:
        """当前佩戴的勋章 id；0 = 未佩戴。

        get_medal_data(450)、get_main_data(field 24/43)、get_player_card 三处都要读同一个值，
        否则会出现「列表里能戴、主界面不显示、刷新又变回去」的自相矛盾。
        """
        with closing(self._connect()) as db:
            row = db.execute('SELECT on_medal_id FROM medal_equip WHERE uid=?', (self.uid,)).fetchone()
        return int(row[0]) if row else 0

    def set_on_medal(self, medal_id: int) -> None:
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO medal_equip(uid, on_medal_id) VALUES(?,?)
                   ON CONFLICT(uid) DO UPDATE SET on_medal_id=excluded.on_medal_id''',
                (self.uid, int(medal_id)),
            )

    # --- Block 7: Openworld & ScDLC ---

    def ow_entity_states(self, map_id: int) -> dict[int, list[tuple[int, int]]]:
        """Return {area_id: [(entity_id, entity_state), ...]} for an Openworld map."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT area_id, entity_id, entity_state FROM ow_entity_states WHERE uid=? AND map_id=?',
                (self.uid, int(map_id)),
            ).fetchall()
        out: dict[int, list[tuple[int, int]]] = {}
        for aid, eid, st in rows:
            out.setdefault(int(aid), []).append((int(eid), int(st)))
        return out

    def save_ow_entity_states(self, map_id: int, area_id: int, entities: list[tuple[int, int]]) -> None:
        """Persist Openworld area entity states."""
        with closing(self._connect()) as db, db:
            for eid, st in entities:
                db.execute(
                    '''INSERT INTO ow_entity_states(uid, map_id, area_id, entity_id, entity_state)
                       VALUES(?,?,?,?,?)
                       ON CONFLICT(uid, map_id, area_id, entity_id) DO UPDATE SET
                           entity_state=excluded.entity_state''',
                    (self.uid, int(map_id), int(area_id), int(eid), int(st)),
                )

    def scdlc_avatars(self, defaults: dict[int, dict]) -> list[dict]:
        """Return persisted ScDLC avatars, seeding max-level defaults on first access."""
        with closing(self._connect()) as db, db:
            rows = {
                int(r[0]): {
                    'avatar_id': int(r[0]),
                    'level': int(r[1]),
                    'talents': json.loads(r[2]),
                    'equip_talents': json.loads(r[3]),
                }
                for r in db.execute(
                    'SELECT avatar_id, level, talents_json, equip_talents_json FROM scdlc_avatars WHERE uid=?',
                    (self.uid,),
                ).fetchall()
            }
            for aid, d in defaults.items():
                if aid not in rows:
                    db.execute(
                        'INSERT OR IGNORE INTO scdlc_avatars VALUES(?,?,?,?,?)',
                        (self.uid, aid, d['level'], json.dumps(d['talents']), json.dumps(d['equip_talents'])),
                    )
                    rows[aid] = {'avatar_id': aid, **d}
        return [rows[k] for k in sorted(rows)]

    # --- Block 8: Mail, SignIn, AvatarArtifact & WarshipAvatar ---

    def mail_states(self) -> dict[int, dict]:
        """Return {mail_id: {is_read, is_taken, is_deleted}}."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT mail_id, is_read, is_taken, is_deleted FROM mail_states WHERE uid=?',
                (self.uid,),
            ).fetchall()
        return {
            int(r[0]): {'is_read': bool(r[1]), 'is_taken': bool(r[2]), 'is_deleted': bool(r[3])}
            for r in rows
        }

    def update_mail_state(self, mail_id: int, *, is_read: bool | None = None,
                          is_taken: bool | None = None, is_deleted: bool | None = None) -> None:
        """Persist read/taken/deleted flags for a mail_id."""
        cur = self.mail_states().get(int(mail_id), {'is_read': False, 'is_taken': False, 'is_deleted': False})
        r = cur['is_read'] if is_read is None else bool(is_read)
        t = cur['is_taken'] if is_taken is None else bool(is_taken)
        d = cur['is_deleted'] if is_deleted is None else bool(is_deleted)
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO mail_states(uid, mail_id, is_read, is_taken, is_deleted) VALUES(?,?,?,?,?)
                   ON CONFLICT(uid, mail_id) DO UPDATE SET
                       is_read=excluded.is_read, is_taken=excluded.is_taken, is_deleted=excluded.is_deleted''',
                (self.uid, int(mail_id), int(r), int(t), int(d)),
            )

    def signin_status(self, today_key: str) -> tuple[bool, int]:
        """Return (is_need_sign_in, sign_count)."""
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT last_day, sign_count FROM signin_state WHERE uid=?',
                (self.uid,),
            ).fetchone()
        if row is None:
            return True, 0
        return str(row[0]) != today_key, int(row[1])

    def claim_signin(self, today_key: str, reward_item_id: int) -> int | None:
        """Claim daily sign-in if not yet claimed today; returns new sign_count or None."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT last_day, sign_count FROM signin_state WHERE uid=?',
                (self.uid,),
            ).fetchone()
            if row is not None and str(row[0]) == today_key:
                return None
            new_cnt = (int(row[1]) if row else 0) + 1
            db.execute(
                '''INSERT INTO signin_state(uid, last_day, sign_count) VALUES(?,?,?)
                   ON CONFLICT(uid) DO UPDATE SET last_day=excluded.last_day, sign_count=excluded.sign_count''',
                (self.uid, today_key, new_cnt),
            )
            if reward_item_id > 0:
                db.execute(
                    '''INSERT INTO materials VALUES(?,?,?)
                       ON CONFLICT(uid,item_id) DO UPDATE SET num=num+excluded.num''',
                    (self.uid, int(reward_item_id), 1),
                )
            return new_cnt

    def avatar_artifacts(self) -> dict[int, dict]:
        """Return {avatar_id: {artifact_id, level}}."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT avatar_id, artifact_id, level FROM avatar_artifacts WHERE uid=?',
                (self.uid,),
            ).fetchall()
        return {int(r[0]): {'artifact_id': int(r[1]), 'level': int(r[2])} for r in rows}

    def set_avatar_artifact(self, avatar_id: int, artifact_id: int, level: int) -> None:
        """Persist avatar augment core unlock/level."""
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO avatar_artifacts(uid, avatar_id, artifact_id, level) VALUES(?,?,?,?)
                   ON CONFLICT(uid, avatar_id) DO UPDATE SET artifact_id=excluded.artifact_id, level=excluded.level''',
                (self.uid, int(avatar_id), int(artifact_id), int(level)),
            )

    def warship_avatar(self) -> tuple[int, int]:
        """Return (first_avatar_id, second_avatar_id) overrides."""
        with closing(self._connect()) as db:
            row = db.execute(
                'SELECT first_avatar_id, second_avatar_id FROM warship_avatar WHERE uid=?',
                (self.uid,),
            ).fetchone()
        if row is None:
            return 0, 0
        return int(row[0]), int(row[1])

    def set_warship_avatar(self, first_id: int, second_id: int) -> None:
        """Persist warship deck avatar IDs."""
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO warship_avatar(uid, first_avatar_id, second_avatar_id) VALUES(?,?,?)
                   ON CONFLICT(uid) DO UPDATE SET
                       first_avatar_id=excluded.first_avatar_id, second_avatar_id=excluded.second_avatar_id''',
                (self.uid, int(first_id), int(second_id)),
            )

    # --- Block 9: DLC, DLCTower, ScDLCTower & Elf ---

    def update_scdlc_avatar(self, avatar_id: int, *, level: int | None = None,
                            talents: list[dict] | None = None, equip_talents: list[int] | None = None) -> None:
        """Update an ScDLC avatar's level, talents, or equipped talent slots."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT level, talents_json, equip_talents_json FROM scdlc_avatars WHERE uid=? AND avatar_id=?',
                (self.uid, int(avatar_id)),
            ).fetchone()
            lv = int(row[0]) if row else 90
            tl = json.loads(row[1]) if row else []
            eq = json.loads(row[2]) if row else []
            if level is not None:
                lv = int(level)
            if talents is not None:
                tl = talents
            if equip_talents is not None:
                eq = [int(x) for x in equip_talents]
            db.execute(
                '''INSERT INTO scdlc_avatars(uid, avatar_id, level, talents_json, equip_talents_json)
                   VALUES(?,?,?,?,?)
                   ON CONFLICT(uid, avatar_id) DO UPDATE SET
                       level=excluded.level, talents_json=excluded.talents_json,
                       equip_talents_json=excluded.equip_talents_json''',
                (self.uid, int(avatar_id), lv, json.dumps(tl), json.dumps(eq)),
            )

    def dlc_avatars(self, defaults: dict[int, dict]) -> list[dict]:
        """Return persisted DLC (APHO 1) avatars, seeding defaults on first access."""
        with closing(self._connect()) as db, db:
            rows = {
                int(r[0]): {
                    'avatar_id': int(r[0]),
                    'talents': json.loads(r[1]),
                    'equip_talents': json.loads(r[2]),
                }
                for r in db.execute(
                    'SELECT avatar_id, talents_json, equip_talents_json FROM dlc_avatars WHERE uid=?',
                    (self.uid,),
                ).fetchall()
            }
            for aid, d in defaults.items():
                if aid not in rows:
                    db.execute(
                        'INSERT OR IGNORE INTO dlc_avatars VALUES(?,?,?,?)',
                        (self.uid, aid, json.dumps(d['talents']), json.dumps(d['equip_talents'])),
                    )
                    rows[aid] = {'avatar_id': aid, **d}
        return [rows[k] for k in sorted(rows)]

    def update_dlc_avatar(self, avatar_id: int, *, talents: list[dict] | None = None,
                          equip_talents: list[int] | None = None) -> None:
        """Update DLC avatar talents or equipped slots."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT talents_json, equip_talents_json FROM dlc_avatars WHERE uid=? AND avatar_id=?',
                (self.uid, int(avatar_id)),
            ).fetchone()
            tl = json.loads(row[0]) if row else []
            eq = json.loads(row[1]) if row else []
            if talents is not None:
                tl = talents
            if equip_talents is not None:
                eq = [int(x) for x in equip_talents]
            db.execute(
                '''INSERT INTO dlc_avatars(uid, avatar_id, talents_json, equip_talents_json) VALUES(?,?,?,?)
                   ON CONFLICT(uid, avatar_id) DO UPDATE SET
                       talents_json=excluded.talents_json, equip_talents_json=excluded.equip_talents_json''',
                (self.uid, int(avatar_id), json.dumps(tl), json.dumps(eq)),
            )

    def dlc_tower(self, schedule_id: int) -> dict:
        """Return DLC tower state."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT schedule_id, progress, max_progress, floor_scores_json FROM dlc_tower WHERE uid=?',
                (self.uid,),
            ).fetchone()
            if row is None:
                db.execute('INSERT INTO dlc_tower VALUES(?,?,?,?,?)', (self.uid, int(schedule_id), 0, 0, '{}'))
                return {'schedule_id': int(schedule_id), 'progress': 0, 'max_progress': 0, 'floor_scores': {}}
            if int(row[0]) != int(schedule_id):
                db.execute('UPDATE dlc_tower SET schedule_id=?,progress=0,max_progress=0,floor_scores_json=? WHERE uid=?', (int(schedule_id),'{}',self.uid))
                return {'schedule_id': int(schedule_id), 'progress': 0, 'max_progress': 0, 'floor_scores': {}}
            return {
                'schedule_id': int(row[0]),
                'progress': int(row[1]),
                'max_progress': int(row[2]),
                'floor_scores': {int(k): int(v) for k, v in json.loads(row[3]).items()},
            }

    def save_dlc_tower(self, st: dict) -> None:
        """Persist DLC tower state."""
        with closing(self._connect()) as db, db:
            db.execute(
                '''UPDATE dlc_tower SET schedule_id=?, progress=?, max_progress=?, floor_scores_json=?
                   WHERE uid=?''',
                (
                    int(st['schedule_id']),
                    int(st['progress']),
                    int(st['max_progress']),
                    json.dumps({str(k): v for k, v in st['floor_scores'].items()}),
                    self.uid,
                ),
            )

    def scdlc_tower(self, schedule_id: int, max_floor: int) -> dict:
        """Return ScDLC tower state."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT schedule_id, cur_floor, max_floor, max_score FROM scdlc_tower WHERE uid=?',
                (self.uid,),
            ).fetchone()
            if row is None:
                db.execute('INSERT INTO scdlc_tower VALUES(?,?,?,?,?)',
                           (self.uid, int(schedule_id), 0, int(max_floor), 0))
                return {'schedule_id': int(schedule_id), 'cur_floor': 0, 'max_floor': int(max_floor), 'max_score': 0}
            if int(row[0]) != int(schedule_id):
                db.execute('UPDATE scdlc_tower SET schedule_id=?,cur_floor=0,max_floor=?,max_score=0 WHERE uid=?', (int(schedule_id),int(max_floor),self.uid))
                return {'schedule_id': int(schedule_id), 'cur_floor': 0, 'max_floor': int(max_floor), 'max_score': 0}
            return {
                'schedule_id': int(row[0]),
                'cur_floor': int(row[1]),
                'max_floor': int(row[2]),
                'max_score': int(row[3]),
            }

    def save_scdlc_tower(self, st: dict) -> None:
        """Persist ScDLC tower state."""
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE scdlc_tower SET schedule_id=?, cur_floor=?, max_floor=?, max_score=? WHERE uid=?',
                (int(st['schedule_id']), int(st['cur_floor']), int(st['max_floor']), int(st['max_score']), self.uid),
            )

    def elf_progress(self) -> dict[int, dict]:
        """Return {elf_id: {level, exp, star, skills}}."""
        with closing(self._connect()) as db:
            rows = db.execute(
                'SELECT elf_id, level, exp, star, skills_json FROM elf_progress WHERE uid=?',
                (self.uid,),
            ).fetchall()
        return {
            int(r[0]): {
                'level': int(r[1]),
                'exp': int(r[2]),
                'star': int(r[3]),
                'skills': json.loads(r[4]),
            }
            for r in rows
        }

    def update_elf(self, elf_id: int, *, level: int | None = None, exp: int | None = None,
                   star: int | None = None, skills: dict[int, int] | None = None) -> dict:
        """Update Elf level/exp/star/skills in SQLite."""
        cur = self.elf_progress().get(int(elf_id))
        if cur is None:
            e0 = (SAVE.table('Elfs') or [{}])[0]
            base = next((e for e in (e0.get('Elves') or []) if int(e.get('ElfId') or 0) == int(elf_id)), {})
            cur = {
                'level': int(base.get('Level') or 1),
                'exp': int(base.get('Exp') or 0),
                'star': int(base.get('Star') or 1),
                'skills': {
                    int(sk.get('SkillId') or 0): int(sk.get('SkillLevel') or 1)
                    for sk in (base.get('SkillLists') or [])
                    if int(sk.get('SkillId') or 0) > 0
                },
            }
        else:
            cur['skills'] = {int(k): int(v) for k, v in cur['skills'].items()}
        if level is not None:
            cur['level'] = int(level)
        if exp is not None:
            cur['exp'] = int(exp)
        if star is not None:
            cur['star'] = int(star)
        if skills is not None:
            cur['skills'].update({int(k): int(v) for k, v in skills.items()})
        with closing(self._connect()) as db, db:
            db.execute(
                '''INSERT INTO elf_progress(uid, elf_id, level, exp, star, skills_json) VALUES(?,?,?,?,?,?)
                   ON CONFLICT(uid, elf_id) DO UPDATE SET
                       level=excluded.level, exp=excluded.exp,
                       star=excluded.star, skills_json=excluded.skills_json''',
                (self.uid, int(elf_id), cur['level'], cur['exp'], cur['star'],
                 json.dumps({str(k): v for k, v in cur['skills'].items()})),
            )
        return cur

    # --- Block 10: OpenworldEndless & OpenworldQuest ---

    def ow_endless(self, endless_type: int, default_group_level: int = 35) -> dict:
        """Return OpenworldEndless (Dirac/Quantum) state."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT group_level, finish_groups_json, score FROM ow_endless_state WHERE uid=? AND endless_type=?',
                (self.uid, int(endless_type)),
            ).fetchone()
            if row is None:
                db.execute(
                    'INSERT INTO ow_endless_state VALUES(?,?,?,?,?)',
                    (self.uid, int(endless_type), int(default_group_level), '[]', 0),
                )
                return {'group_level': int(default_group_level), 'finish_groups': [], 'score': 0}
            return {
                'group_level': int(row[0]),
                'finish_groups': json.loads(row[1]),
                'score': int(row[2]),
            }

    def save_ow_endless(self, endless_type: int, st: dict) -> None:
        """Persist OpenworldEndless state."""
        with closing(self._connect()) as db, db:
            db.execute(
                '''UPDATE ow_endless_state SET group_level=?, finish_groups_json=?, score=?
                   WHERE uid=? AND endless_type=?''',
                (int(st['group_level']), json.dumps(st['finish_groups']), int(st['score']),
                 self.uid, int(endless_type)),
            )

    def ow_quests(self, map_id: int, pool: list[dict]) -> dict:
        """Return or initialize 5 Openworld quest slots for map_id."""
        with closing(self._connect()) as db, db:
            row = db.execute(
                'SELECT slots_json, refresh_left FROM ow_quests WHERE uid=? AND map_id=?',
                (self.uid, int(map_id)),
            ).fetchone()
            if row is None:
                slots = [
                    {
                        'quest_id': int(q['quest_id']),
                        'status': 0,  # None/Available
                        'progress': 0,
                        'reward_id': int(q['reward_id']),
                        'reward_star': int(q['reward_star']),
                    }
                    for q in pool[:5]
                ]
                db.execute('INSERT INTO ow_quests VALUES(?,?,?,?)', (self.uid, int(map_id), json.dumps(slots), 3))
                return {'slots': slots, 'refresh_left': 3}
            return {'slots': json.loads(row[0]), 'refresh_left': int(row[1])}

    def save_ow_quests(self, map_id: int, st: dict) -> None:
        """Persist Openworld quest slots."""
        with closing(self._connect()) as db, db:
            db.execute(
                'UPDATE ow_quests SET slots_json=?, refresh_left=? WHERE uid=? AND map_id=?',
                (json.dumps(st['slots']), int(st['refresh_left']), self.uid, int(map_id)),
            )
