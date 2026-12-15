"""Convertit les spawns de créatures de la base « world » VMaNGOS en un fichier binaire lu par le viewer.

Le client du jeu ne contient pas la position des créatures (elle est côté serveur) : on la prend dans
la base de l'émulateur VMaNGOS (patch 1.12), publiée en SQLite :
    https://github.com/vmangos/core/releases/tag/db_latest  (db-sqlite-*.zip -> sqlite-dump/mangos.sqlite)

Usage :
    python tools/vmangos_creatures.py <mangos.sqlite> [data/creatures.bin]

Ce qui est retenu (patch 10 = 1.12) :
  - spawns présents au patch 10, hors événements (game_event_creature > 0 : fêtes, invasions, nuit) ;
  - pools (une créature parmi plusieurs emplacements) : les max_limit premiers spawns de chaque pool ;
  - entrée : id, ou l'une des id2..id5 (choix déterministe par guid) ;
  - apparence : creature_addon.display_id, sinon display_id1..4 du modèle tiré selon leurs
    probabilités (déterministe par guid), avec son display_scale ;
  - armes : creature_equip_template (equipment_id du modèle ou de creature_addon ; une ligne tirée
    selon les probabilités), objets -> item_template.display_id ; position (sheath_state) ;
  - sans les déclencheurs invisibles (noms « Trigger », « (DND) », apparences invisibles connues).

Format (petit-boutiste), voir src/world/CreatureSpawns.hpp :
    en-tête   : 'WCRE', version, nombre de modèles, de spawns, de points de chemin, taille des noms
    modèles   : entry u32, nom (décalage) u32, niveau min u8, max u8, rang u8, type u8, vitesse de marche f32
    spawns    : guid u32, entry u32, display u32, map u16, mouvement u8, armes u8 (0 rengainées, 1 en main,
                2 à distance), x y z o f32, échelle f32, errance f32, premier point u32, nombre de points u32,
                armes : main droite, main gauche, distance u32 (ItemDisplayInfo, 0 : aucune ; bit 31 de la main
                gauche : bouclier)
    points    : x y z o f32, attente u32 (ms)
    noms      : chaînes UTF-8 terminées par 0
"""

import sqlite3
import struct
import sys
from pathlib import Path

PATCH = 10
INVISIBLE_DISPLAYS = {11686, 13069, 15294, 15435, 16191, 14501, 13348}


def mix(guid, salt):
    """Hachage entier déterministe (choix reproductibles d'une conversion à l'autre)."""
    h = (guid * 0x9E3779B1 + salt * 0x85EBCA77) & 0xFFFFFFFF
    h ^= h >> 15
    h = (h * 0x2C1B3C6D) & 0xFFFFFFFF
    h ^= h >> 12
    return h


def latest_by_patch(rows, key):
    """Garde, pour chaque clé, la ligne du patch le plus récent <= PATCH (colonne 'patch')."""
    best = {}
    for r in rows:
        if r["patch"] > PATCH:
            continue
        k = r[key]
        if k not in best or r["patch"] > best[k]["patch"]:
            best[k] = r
    return best


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    source = Path(sys.argv[1])
    target = Path(sys.argv[2]) if len(sys.argv) > 2 else Path(__file__).resolve().parent.parent / "data" / "creatures.bin"
    db = sqlite3.connect(f"file:{source}?mode=ro", uri=True)
    db.row_factory = sqlite3.Row

    templates = latest_by_patch(db.execute("select * from creature_template"), "entry")
    items = latest_by_patch(db.execute("select entry, patch, class, subclass, display_id from item_template"), "entry")
    equipment = {}
    for r in db.execute(
        "select * from creature_equip_template where patch_min <= ? and patch_max >= ? order by entry", (PATCH, PATCH)
    ):
        equipment.setdefault(r["entry"], []).append(r)

    def weapons(guid, equipment_id):
        rows = equipment.get(equipment_id)
        if not rows:
            return (0, 0, 0)
        total = sum(max(r["probability"], 0) for r in rows)
        pick = rows[0]
        if total > 0:
            roll = mix(guid, 3) % total
            for r in rows:
                if roll < r["probability"]:
                    pick = r
                    break
                roll -= r["probability"]
        def display(i, shield_bit):
            item = items.get(i)
            if item is None:
                return 0
            shield = item["class"] == 4 and item["subclass"] == 6  # armure / bouclier
            return item["display_id"] | (0x80000000 if shield and shield_bit else 0)

        return (display(pick["item1"], False), display(pick["item2"], True), display(pick["item3"], False))
    addons = latest_by_patch(db.execute("select * from creature_addon"), "guid")
    event_only = {r[0] for r in db.execute("select guid from game_event_creature where event > 0")}

    # Pools : seuls les max_limit premiers spawns (par guid) de chaque pool sont gardés.
    limits = {r[0]: r[1] for r in db.execute("select entry, max_limit from pool_template")}
    pooled = {}
    for guid, pool in db.execute(
        "select guid, pool_entry from pool_creature where patch_min <= ? and patch_max >= ? order by guid", (PATCH, PATCH)
    ):
        pooled.setdefault(pool, []).append(guid)
    pool_dropped = set()
    for pool, guids in pooled.items():
        keep = limits.get(pool, 1) or len(guids)
        pool_dropped.update(guids[keep:])

    def invisible(t):
        name = t["name"] or ""
        return (
            (t["flags_extra"] & 0x80)
            or "Trigger" in name
            or "(DND)" in name
            or "[DND]" in name
            or t["display_id1"] in INVISIBLE_DISPLAYS
        )

    # Chemins : par guid (creature_movement), sinon par entrée (creature_movement_template, chemin 0).
    paths_by_guid = {}
    for r in db.execute("select * from creature_movement order by id, point"):
        paths_by_guid.setdefault(r["id"], []).append(r)
    paths_by_entry = {}
    for r in db.execute("select * from creature_movement_template where path_id = 0 order by entry, point"):
        paths_by_entry.setdefault(r["entry"], []).append(r)

    spawns, waypoints, used_entries = [], [], set()
    skipped = {"patch": 0, "event": 0, "pool": 0, "invisible": 0, "no display": 0, "no template": 0}
    for c in db.execute("select * from creature order by guid"):
        guid = c["guid"]
        if not (c["patch_min"] <= PATCH <= c["patch_max"]):
            skipped["patch"] += 1
            continue
        if guid in event_only:
            skipped["event"] += 1
            continue
        if guid in pool_dropped:
            skipped["pool"] += 1
            continue
        ids = [i for i in (c["id"], c["id2"], c["id3"], c["id4"], c["id5"]) if i]
        entry = ids[mix(guid, 1) % len(ids)] if ids else 0
        t = templates.get(entry)
        if t is None:
            skipped["no template"] += 1
            continue
        if invisible(t):
            skipped["invisible"] += 1
            continue

        display, scale = 0, 1.0
        addon = addons.get(guid)
        if addon is not None and addon["display_id"]:
            display = addon["display_id"]
        choices = [
            (t[f"display_id{i}"], t[f"display_probability{i}"], t[f"display_scale{i}"]) for i in range(1, 5) if t[f"display_id{i}"]
        ]
        if choices and not display:
            total = sum(p for _, p, _ in choices)
            if total > 0:
                roll = mix(guid, 2) % total
                for d, p, s in choices:
                    if roll < p:
                        display, scale = d, s
                        break
                    roll -= p
            else:
                display, scale = choices[0][0], choices[0][2]
        elif choices:
            scale = next((s for d, _, s in choices if d == display), choices[0][2])
        if not display:
            skipped["no display"] += 1
            continue
        if display in INVISIBLE_DISPLAYS:
            skipped["invisible"] += 1
            continue
        if scale <= 0:
            scale = 1.0

        movement = c["movement_type"]
        first, count = len(waypoints), 0
        if movement == 2:
            path = paths_by_guid.get(guid) or paths_by_entry.get(entry) or []
            for p in path:
                waypoints.append((p["position_x"], p["position_y"], p["position_z"], p["orientation"], p["waittime"]))
            count = len(path)
            if count == 0:
                movement = 0
        used_entries.add(entry)
        equipment_id = addon["equipment_id"] if addon is not None and addon["equipment_id"] else t["equipment_id"]
        sheath = addon["sheath_state"] if addon is not None else 1
        spawns.append(
            (guid, entry, display, c["map"], movement, min(sheath, 2), c["position_x"], c["position_y"],
             c["position_z"], c["orientation"], scale, c["wander_distance"], first, count) + weapons(guid, equipment_id)
        )

    names = bytearray()
    template_records = []
    for entry in sorted(used_entries):
        t = templates[entry]
        offset = len(names)
        names += (t["name"] or "").encode("utf-8") + b"\0"
        template_records.append(
            (entry, offset, min(t["level_min"], 255), min(t["level_max"], 255), t["rank"], t["type"], t["speed_walk"])
        )

    target.parent.mkdir(parents=True, exist_ok=True)
    with open(target, "wb") as f:
        f.write(struct.pack("<4s5I", b"WCRE", 2, len(template_records), len(spawns), len(waypoints), len(names)))
        for r in template_records:
            f.write(struct.pack("<2I4Bf", *r))
        for s in spawns:
            f.write(struct.pack("<3IH2B6f5I", *s))
        for w in waypoints:
            f.write(struct.pack("<4fI", *w))
        f.write(names)

    maps = {}
    for s in spawns:
        maps[s[3]] = maps.get(s[3], 0) + 1
    print(f"{len(spawns)} spawns, {len(template_records)} créatures, {len(waypoints)} points de chemin -> {target}")
    print("par carte :", ", ".join(f"{m}: {n}" for m, n in sorted(maps.items(), key=lambda kv: -kv[1])[:8]))
    print("écartés :", ", ".join(f"{k} {v}" for k, v in skipped.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
