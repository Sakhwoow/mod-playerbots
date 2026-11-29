-- Освобождаем номера (id), которые апстрим mod-playerbots занимает явными значениями в своих текстовых миграциях.
-- Наши строки ai_playerbot_texts получили эти номера автонумерацией; код обращается к текстам по имени, поэтому номер не важен.
-- Не трогаем строки, у которых id и имя совпадают с апстримными (их миграции сами удаляют и вставляют по имени).
-- Поле id имеет тип smallint (до 32767), поэтому сдвиг на 20000.
UPDATE `ai_playerbot_texts`
SET `id` = `id` + 20000
WHERE `id` IN (1766, 1830, 1914, 1915, 1916, 1917, 1918, 1919, 1920, 1921, 1922, 1923, 1924, 1925, 1926, 1927, 1928, 1929, 1930, 1931, 1932, 1933, 1934, 1935, 1936, 1937, 1938, 1939, 1940, 1941, 1942, 1943, 1944, 1945, 1946, 1947)
  AND (`id`, `name`) NOT IN (
    (1766, 'rpg_unknown_status_error'),
    (1830, 'craft_usage'),
    (1914, 'gameobject_unavailable_error'),
    (1915, 'gameobject_disallowed_error'),
    (1916, 'gameobject_outside_loot_distance_error'),
    (1917, 'gameobject_not_eligible_error'),
    (1918, 'gameobject_cannot_interact_error'),
    (1919, 'gameobject_cannot_loot_error'),
    (1920, 'gameobject_stay_out_of_range_error'),
    (1921, 'gameobject_approach_unavailable_error'),
    (1922, 'gameobject_open_failed_error'),
    (1923, 'gameobject_open_requested'),
    (1924, 'gameobject_loot_queued'),
    (1925, 'gameobject_nonloot_locked_error'),
    (1926, 'gameobject_interact_out_of_range_error'),
    (1927, 'gameobject_interaction_requested'),
    (1928, 'rpg_gather_no_profession_error'),
    (1929, 'calc_item_breakdown'),
    (1930, 'class_role_assistant'),
    (1931, 'class_role_preferred_spec_bot'),
    (1932, 'class_role_bot'),
    (1933, 'class_role_none'),
    (1934, 'class_role_handover'),
    (1935, 'class_role_krosh_mage_tank'),
    (1936, 'class_role_kiggler_moonkin_tank'),
    (1937, 'class_role_leotheras_warlock_tank'),
    (1938, 'class_role_capernian_warlock_tank'),
    (1939, 'class_role_sanguinar_debuff_hunter'),
    (1940, 'class_role_class_mage'),
    (1941, 'class_role_class_balance_druid'),
    (1942, 'class_role_class_warlock'),
    (1943, 'class_role_class_demonology_warlock'),
    (1944, 'class_role_class_hunter'),
    (1945, 'craft_no_professions'),
    (1946, 'class_role_zerevor_mage_tank'),
    (1947, 'class_role_illidan_warlock_tank'));
