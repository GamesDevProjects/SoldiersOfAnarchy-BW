-- Soldiers of Anarchy: Basov Works - Universal BWLauncher manifest
-- Single recommended BW ORIGINAL launch plaque + 3 non-overlapping engine/graphics/gameplay Settings tabs.

local exe_dir = bw.env.exe_dir()
local script_dir = bw.env.script_dir()
local ini_path = bw.fs.join(exe_dir, "soa_bw.ini")
local validation_stamp_path = bw.fs.join(script_dir, ".bw_validated_v1.json")

local ACHIEVEMENTS_GAME_ID = "soldiers-of-anarchy-bw"
local ACHIEVEMENTS_CATALOG_FILE = "achievements_catalog.json"
local ACHIEVEMENTS_STATE_FILE = "achievements.json"
local ACHIEVEMENTS_ATLAS_FILE = "achievements_atlas.png"
local ACHIEVEMENTS_ATLAS_COLS = 16
local ACHIEVEMENTS_ATLAS_CELL_PX = 64
local ACHIEVEMENTS_ATLAS_LOCKED_ROW_OFFSET = 3

local SHA_RU_112178 = "00aa7039e6796d1ccb4368989afcbecc7478e92c9c653b05ef2da657cfbb4393"
local SHA_EN_112178 = "4dc7e16a58154a01fcae1235dfda98034a6d5ca3491fcd7f47a4d464d3c90bc2"
local SHA_US_11071_SECUROM = "488e620fb5dc78c3c0b5ce4cbe01954f8e69778cbc2d88fae189664114e05355"
local SHA_EU_112177_PROTECTCD = "d398d1cb9eaa0b97f9a2bd184df398e79550508d4c1518e84dc9a8711709d682"
local SOA_112178_SIZE = 4706304
local MAX_INSPECT_EXE_SIZE = 16 * 1024 * 1024

local REQUIRED_CORE_FILES = {
  "soa.exe",
  "binkw32.dll",
  "1.1.0.71-1.1.1.118.ubn",
  "data.ubn",
  "gui.ubn",
  "missions.ubn",
  "objects.ubn",
  "sounds.ubn",
  "terrain.ubn",
  "textures.ubn",
  "videos.ubn",
}

local IG2_SKIP_LIST = {
  "DirectX8/",
  "fpupdate.exe",
  "uninstall.exe",
  "links.txt",
}

local COPY_DIR_SKIP_LIST = {
  "DirectX8/",
  "fpupdate.exe",
  "uninstall.exe",
  "links.txt",
  "bw_launcher/",
  "bw_launcher.exe",
  "bw_assets/",
  "version.dll",
  "ddraw.dll",
  "D3DImm.dll",
  "dgVoodoo.conf",
  "soa_bw.ini",
  "soa_bw.log",
  "soa_bw_dx7.log",
}

local function is_verified_soa_sha(sha)
  return sha == SHA_RU_112178 or sha == SHA_EN_112178
end

local function normalize_dir_key(path)
  if type(path) ~= "string" then return "" end
  local norm = string.lower(string.gsub(path, "\\", "/"))
  norm = string.gsub(norm, "/+$", "")
  return norm
end

local function read_validation_stamp()
  local data = bw.config.read_json(validation_stamp_path)
  if type(data) ~= "table" then return nil end
  local sha = data.soa_sha256 or data.sha256
  if type(sha) ~= "string" or type(data.sizes) ~= "table" then
    return nil
  end
  data.soa_sha256 = string.lower(sha)
  return data
end

-- Dynamic edition detection cache keyed by soa.exe size and stamp revision.
local edition_cache = nil
local edition_stamp_rev = 0

local function edition_info_for(sha, unverified, lang)
  if sha == SHA_RU_112178 then
    return {
      lang = "ru",
      edition_en = "Russobit-M RU · v1.1.2.178",
      edition_ru = "Руссобит-М RU · v1.1.2.178",
    }
  elseif sha == SHA_EN_112178 then
    return {
      lang = "en",
      edition_en = "Retail EN · v1.1.2.178",
      edition_ru = "Retail EN · v1.1.2.178",
    }
  elseif unverified then
    if lang == "ru" then
      return {
        lang = "ru",
        edition_en = "RU · v1.1.2.178 (unverified)",
        edition_ru = "RU · v1.1.2.178 (непроверенная)",
      }
    elseif lang == "en" then
      return {
        lang = "en",
        edition_en = "EN · v1.1.2.178 (unverified)",
        edition_ru = "EN · v1.1.2.178 (непроверенная)",
      }
    end
    return {
      lang = nil,
      edition_en = "Custom · v1.1.2.178",
      edition_ru = "Нестандартная · v1.1.2.178",
    }
  end
  return {
    lang = nil,
    edition_en = "Retail v1.1.2.178",
    edition_ru = "Версия v1.1.2.178",
  }
end

local function inspect_soa_binary(soa_path, file_size)
  local sha = bw.hash.sha256_file(soa_path)
  if type(sha) == "string" then
    sha = string.lower(sha)
  else
    sha = nil
  end

  if sha == SHA_RU_112178 and file_size == SOA_112178_SIZE then
    return {
      status = "ru_112178",
      sha = sha,
      size = file_size,
      lang = "ru",
      unverified = false,
    }
  end
  if sha == SHA_EN_112178 and file_size == SOA_112178_SIZE then
    return {
      status = "en_112178",
      sha = sha,
      size = file_size,
      lang = "en",
      unverified = false,
    }
  end
  if sha == SHA_US_11071_SECUROM then
    return {
      status = "securom",
      sha = sha,
      size = file_size,
      known_v10 = true,
    }
  end
  if sha == SHA_EU_112177_PROTECTCD then
    return {
      status = "protectcd",
      sha = sha,
      size = file_size,
      known_112177 = true,
    }
  end

  local buf = nil
  if file_size and file_size <= MAX_INSPECT_EXE_SIZE then
    buf = bw.bytes.from_file(soa_path)
    if buf then
      if buf:find(".cms_t") ~= nil then
        return {
          status = "securom",
          sha = sha,
          size = file_size,
          known_v10 = false,
        }
      end
      if buf:find("No product CD found") ~= nil then
        return {
          status = "protectcd",
          sha = sha,
          size = file_size,
          known_112177 = false,
        }
      end
    end
  end

  if file_size ~= SOA_112178_SIZE then
    return {
      status = "wrong_size",
      sha = sha,
      size = file_size,
    }
  end

  if not buf then
    return {
      status = "unreadable",
      sha = sha,
      size = file_size,
    }
  end

  local detected_lang = nil
  if buf:find("language: russian") ~= nil then
    detected_lang = "ru"
  elseif buf:find("language: english") ~= nil then
    detected_lang = "en"
  end

  return {
    status = "unverified_112178",
    sha = sha,
    size = file_size,
    lang = detected_lang,
    unverified = true,
  }
end

local function inspect_installed_edition()
  local soa_exe = bw.fs.join(exe_dir, "soa.exe")
  if not bw.fs.is_file(soa_exe) then
    edition_cache = {
      exists = false,
      size = nil,
      stamp_rev = edition_stamp_rev,
      info = edition_info_for(nil, false, nil),
    }
    return edition_cache.info
  end

  local size = bw.fs.file_size(soa_exe)
  if edition_cache
    and edition_cache.exists
    and edition_cache.size == size
    and edition_cache.stamp_rev == edition_stamp_rev
  then
    return edition_cache.info
  end

  local info = nil
  local stamp = read_validation_stamp()
  if stamp and tonumber(stamp.sizes["soa.exe"]) == size then
    if is_verified_soa_sha(stamp.soa_sha256) then
      info = edition_info_for(stamp.soa_sha256, false, nil)
    elseif stamp.unverified == true then
      info = edition_info_for(stamp.soa_sha256, true, stamp.lang)
    end
  end

  if not info then
    local exe_info = inspect_soa_binary(soa_exe, size)
    if exe_info.status == "ru_112178" or exe_info.status == "en_112178" then
      info = edition_info_for(exe_info.sha, false, exe_info.lang)
    elseif exe_info.status == "unverified_112178" then
      info = edition_info_for(exe_info.sha, true, exe_info.lang)
    else
      info = edition_info_for(nil, false, nil)
    end
  end

  edition_cache = {
    exists = true,
    size = size,
    stamp_rev = edition_stamp_rev,
    info = info,
  }
  return info
end

local function write_validation_stamp(sha, sizes, opts)
  local unverified = (type(opts) == "table" and opts.unverified == true) or false
  local lang = type(opts) == "table" and opts.lang or nil
  local info = edition_info_for(sha, unverified, lang)
  local payload = {
    soa_sha256 = sha,
    sha256 = sha,
    size = sizes["soa.exe"],
    unverified = unverified,
    lang = info.lang,
    edition_label = info.edition_en,
    edition_label_ru = info.edition_ru,
    sizes = sizes,
  }
  local ok, err = bw.config.write_json(validation_stamp_path, payload)
  if not ok then
    bw.ui.log("Failed to write validation stamp: " .. tostring(err))
    return false, err
  end
  edition_stamp_rev = edition_stamp_rev + 1
  edition_cache = {
    exists = true,
    size = sizes["soa.exe"],
    stamp_rev = edition_stamp_rev,
    info = info,
  }
  return true, nil
end

local function check_fast_validation()
  local actual_sizes = {}
  for i = 1, #REQUIRED_CORE_FILES do
    local name = REQUIRED_CORE_FILES[i]
    local full_path = bw.fs.join(exe_dir, name)
    if not bw.fs.is_file(full_path) then
      return false
    end
    local sz = bw.fs.file_size(full_path)
    if not sz or sz <= 0 then
      return false
    end
    actual_sizes[name] = sz
  end

  if actual_sizes["soa.exe"] ~= SOA_112178_SIZE then
    return false
  end

  local stamp = read_validation_stamp()
  if not stamp then
    return false
  end

  for i = 1, #REQUIRED_CORE_FILES do
    local name = REQUIRED_CORE_FILES[i]
    if tonumber(stamp.sizes[name]) ~= actual_sizes[name] then
      return false
    end
  end

  if is_verified_soa_sha(stamp.soa_sha256) then
    return true
  end

  if stamp.unverified == true and #stamp.soa_sha256 == 64 then
    local actual_sha = bw.hash.sha256_file(bw.fs.join(exe_dir, "soa.exe"))
    if type(actual_sha) == "string" and string.lower(actual_sha) == stamp.soa_sha256 then
      return true
    end
  end

  return false
end

local function validate_game_dir(dir)
  local missing = {}
  local missing_patch_ubn = false
  local sizes = {}
  for i = 1, #REQUIRED_CORE_FILES do
    local name = REQUIRED_CORE_FILES[i]
    local full_path = bw.fs.join(dir, name)
    if bw.fs.is_file(full_path) then
      local sz = bw.fs.file_size(full_path)
      if sz and sz > 0 then
        sizes[name] = sz
      else
        missing[#missing + 1] = name
        if name == "1.1.0.71-1.1.1.118.ubn" then
          missing_patch_ubn = true
        end
      end
    else
      missing[#missing + 1] = name
      if name == "1.1.0.71-1.1.1.118.ubn" then
        missing_patch_ubn = true
      end
    end
  end

  local exe_info = {
    status = "missing",
    sha = nil,
    size = 0,
    lang = nil,
    unverified = false,
  }
  if sizes["soa.exe"] then
    exe_info = inspect_soa_binary(bw.fs.join(dir, "soa.exe"), sizes["soa.exe"])
  end

  local is_verified = (exe_info.status == "ru_112178" or exe_info.status == "en_112178")
  local is_unverified_compat = (exe_info.status == "unverified_112178" and #missing == 0)
  return {
    ok = is_verified and (#missing == 0),
    is_unverified_compat = is_unverified_compat,
    soa_status = exe_info.status,
    sha = exe_info.sha,
    soa_size = exe_info.size,
    detected_lang = exe_info.lang,
    known_v10 = exe_info.known_v10,
    known_112177 = exe_info.known_112177,
    missing = missing,
    missing_patch_ubn = missing_patch_ubn,
    sizes = sizes,
  }
end

local function cancel_setup()
  bw.ui.exit()
  return false
end

local function show_securom_step(for_selected_source)
  local actions
  if for_selected_source then
    actions = {
      { id = "back", label = { en = "Choose another source", ru = "Выбрать другой источник" }, primary = true },
      { id = "exit", label = { en = "Exit", ru = "Выход" } },
    }
  else
    actions = {
      { id = "extract", label = { en = "Install from disc or folder", ru = "Установить с диска или из папки" }, primary = true },
      { id = "exit", label = { en = "Exit", ru = "Выход" } },
    }
  end

  local act = bw.ui.wizard_step({
    kind = "error",
    title = {
      en = "Unsupported SecuROM Copy Protection",
      ru = "Обнаружена защита SecuROM",
    },
    body = {
      en = "Detected SecuROM copy protection in soa.exe (for example, the original v1.0 / 1.1.0.71 release). Modern Windows blocks legacy SecuROM drivers, and Basov Works does not bypass DRM. A clean v1.1.2.178 build is required (such as the Russian Russobit-M disc or a clean English v1.1.2.178 installation).",
      ru = "В файле soa.exe обнаружена дисковая защита SecuROM (например, оригинальный релиз v1.0 / 1.1.0.71). Современная Windows блокирует старые драйверы SecuROM, а патч Basov Works не обходит DRM. Требуется чистая сборка v1.1.2.178 (например, русский диск Руссобит-М или чистая английская версия v1.1.2.178).",
    },
    actions = actions,
  })
  if act == "exit" then
    cancel_setup()
  end
end

local function show_protectcd_step(for_selected_source)
  local actions
  if for_selected_source then
    actions = {
      { id = "back", label = { en = "Choose another source", ru = "Выбрать другой источник" }, primary = true },
      { id = "exit", label = { en = "Exit", ru = "Выход" } },
    }
  else
    actions = {
      { id = "extract", label = { en = "Install from disc or folder", ru = "Установить с диска или из папки" }, primary = true },
      { id = "exit", label = { en = "Exit", ru = "Выход" } },
    }
  end

  local act = bw.ui.wizard_step({
    kind = "error",
    title = {
      en = "Unsupported ProtectCD Copy Protection",
      ru = "Обнаружена защита ProtectCD",
    },
    body = {
      en = "Detected a European release with VOB ProtectCD v5 disc check in soa.exe (for example, v1.1.2.177 or EU v1.1.2.178). Basov Works does not bypass DRM, and this protected executable is not supported. A clean v1.1.2.178 build is required (such as the Russian Russobit-M disc or a clean English v1.1.2.178 installation).",
      ru = "В файле soa.exe обнаружена европейская версия с дисковой проверкой VOB ProtectCD v5 (например, v1.1.2.177 или европейская v1.1.2.178). Патч Basov Works не обходит DRM, и этот защищённый исполняемый файл не поддерживается. Требуется чистая сборка v1.1.2.178 (например, русский диск Руссобит-М или чистая английская версия v1.1.2.178).",
    },
    actions = actions,
  })
  if act == "exit" then
    cancel_setup()
  end
end

local function show_unverified_112178_step(res, allow_choose_other)
  local actions = {
    {
      id = "continue",
      label = { en = "Continue and verify on launch", ru = "Продолжить с проверкой при запуске" },
      primary = true,
    },
  }
  if allow_choose_other then
    actions[#actions + 1] = {
      id = "choose_other",
      label = { en = "Choose another folder", ru = "Выбрать другую папку" },
    }
  end
  actions[#actions + 1] = {
    id = "exit",
    label = { en = "Exit", ru = "Выход" },
  }

  local short_sha = res.sha and string.sub(res.sha, 1, 12) or "unknown"
  local act = bw.ui.wizard_step({
    kind = "warning",
    title = {
      en = "Unverified soa.exe build",
      ru = "Нестандартный файл soa.exe",
    },
    body = {
      en = "Found a soa.exe with an unrecognized checksum (not the verified Russobit-M or English v1.1.2.178 build), but its file size matches (4,706,304 bytes) and no legacy disc protection (SecuROM / ProtectCD) was detected.\n\nWhat happens if you click Continue:\n• Your game files on disk will not be modified: Basov Works patches the game in memory on launch.\n• When you start the game, the patch module will verify all engine signatures inside soa.exe.\n• If your build is compatible, the game will launch normally with all fixes active.\n• If critical code differs, the patch will safely abort launch or skip affected fixes (details are written to soa_bw.log). In that case, a standard v1.1.2.178 build is required.",
      ru = "Найден файл soa.exe с неизвестной контрольной суммой (это не эталонная копия Руссобит-М и не проверенная английская v1.1.2.178), но размер файла совпадает (4 706 304 байт), а дисковых защит (SecuROM / ProtectCD) не обнаружено.\n\nЧто произойдёт, если нажать «Продолжить»:\n• Файлы игры на диске не изменятся: патч Basov Works работает только в памяти при запуске.\n• При старте игры патч проверит все ключевые сигнатуры движка внутри soa.exe.\n• Если сборка совместима, игра запустится в обычном режиме со всеми исправлениями.\n• Если код игры отличается в критичных местах, патч безопасно прервёт запуск или пропустит часть исправлений (подробности запишутся в soa_bw.log). В этом случае понадобится стандартная копия v1.1.2.178.",
    },
    status = {
      en = string.format("SHA-256: %s... (4,706,304 bytes)", short_sha),
      ru = string.format("SHA-256: %s... (4 706 304 байт)", short_sha),
    },
    actions = actions,
  })
  if act == "exit" then
    cancel_setup()
  end
  return act
end

local function format_validation_issue(res)
  local parts_en = {}
  local parts_ru = {}

  if res.soa_status == "wrong_size" then
    local short_sha = res.sha and string.sub(res.sha, 1, 12) or "unknown"
    parts_en[#parts_en + 1] = string.format(
      "Incompatible soa.exe build: file size is %d bytes (expected 4,706,304 bytes for v1.1.2.178, SHA-256: %s...). This executable belongs to a different engine build and is not compatible with Basov Works.",
      res.soa_size or 0,
      short_sha
    )
    parts_ru[#parts_ru + 1] = string.format(
      "Несовместимая сборка soa.exe: размер файла %d байт (ожидается 4 706 304 байт для v1.1.2.178, SHA-256: %s...). Этот исполняемый файл относится к другой сборке движка и несовместим с Basov Works.",
      res.soa_size or 0,
      short_sha
    )
  elseif res.soa_status == "unreadable" then
    parts_en[#parts_en + 1] = "Could not read soa.exe to inspect engine compatibility."
    parts_ru[#parts_ru + 1] = "Не удалось прочитать файл soa.exe для проверки совместимости движка."
  elseif res.soa_status == "missing" then
    parts_en[#parts_en + 1] = "soa.exe is missing or empty."
    parts_ru[#parts_ru + 1] = "Файл soa.exe отсутствует или пуст."
  end

  if res.missing_patch_ubn then
    parts_en[#parts_en + 1] = "The patch archive 1.1.0.71-1.1.1.118.ubn is missing: this copy appears unpatched and requires v1.1.2.178."
    parts_ru[#parts_ru + 1] = "Отсутствует архив патча 1.1.0.71-1.1.1.118.ubn: похоже, игра не обновлена и требует версию v1.1.2.178."
  end

  if #res.missing > 0 then
    local list_str = table.concat(res.missing, ", ")
    parts_en[#parts_en + 1] = "Missing or empty core files: " .. list_str .. "."
    parts_ru[#parts_ru + 1] = "Отсутствуют или повреждены обязательные файлы: " .. list_str .. "."
  end

  return {
    en = table.concat(parts_en, "\n"),
    ru = table.concat(parts_ru, "\n"),
  }
end

local function find_ig2_cdrom()
  local drives = bw.env.drives()
  if type(drives) ~= "table" then
    return nil
  end
  for i = 1, #drives do
    local d = drives[i]
    if type(d) == "table" and d.kind == "cdrom" and d.ready == true and type(d.path) == "string" then
      local setup_exe = bw.fs.join(d.path, "setup.exe")
      if bw.fs.is_file(setup_exe) and bw.unpack.is_ig2(setup_exe) then
        return d.path, setup_exe, d.label or ""
      end
    end
  end
  return nil
end

local function make_progress_callback(verb_en, verb_ru)
  return function(done_files, total_files, done_bytes, total_bytes, current_name)
    local total = total_files > 0 and total_files or 1
    local name = (type(current_name) == "string" and current_name ~= "") and current_name or "..."
    if total_bytes and total_bytes > 0 then
      local done_mb = done_bytes / (1024 * 1024)
      local total_mb = total_bytes / (1024 * 1024)
      bw.ui.progress(done_files, total, {
        en = string.format("%s %s (%.1f / %.1f MB)", verb_en, name, done_mb, total_mb),
        ru = string.format("%s %s (%.1f / %.1f МБ)", verb_ru, name, done_mb, total_mb),
      })
    else
      bw.ui.progress(done_files, total, {
        en = string.format("%s %s", verb_en, name),
        ru = string.format("%s %s", verb_ru, name),
      })
    end
  end
end

local function show_completion_step(info, stats)
  local status = nil
  if type(stats) == "table" and (stats.files or 0) > 0 then
    local mb = (stats.bytes or 0) / 1048576
    status = {
      en = string.format("Files: %d (%.0f MB)", stats.files, mb),
      ru = string.format("Файлов: %d (%.0f МБ)", stats.files, mb),
    }
  end
  bw.ui.wizard_step({
    kind = "info",
    title = {
      en = "Game Ready to Play",
      ru = "Игра готова к запуску",
    },
    body = {
      en = "All game files were copied and verified.\nDetected version: " .. info.edition_en .. ".\nGive it a try, friend!",
      ru = "Все файлы успешно скопированы и проверены.\nВерсия игры: " .. info.edition_ru .. ".\nПробуй играть, друг!",
    },
    status = status,
    actions = {
      { id = "continue", label = { en = "Open Launcher", ru = "Перейти в лаунчер" }, primary = true },
    },
  })
end

local function finalize_after_extraction(stats, unverified_accepted)
  edition_cache = nil
  bw.ui.progress(1, 2, {
    en = "Verifying extracted game files...",
    ru = "Проверка распакованных файлов игры...",
  })
  local res = validate_game_dir(exe_dir)
  if res.ok then
    write_validation_stamp(res.sha, res.sizes, { unverified = false, lang = res.detected_lang })
    bw.ui.progress(2, 2, {
      en = "Game files verified.",
      ru = "Файлы игры проверены.",
    })
    local info = edition_info_for(res.sha, false, res.detected_lang)
    show_completion_step(info, stats)
    return true
  end

  if res.is_unverified_compat then
    local accepted = unverified_accepted
    if not accepted then
      local act = show_unverified_112178_step(res, true)
      accepted = (act == "continue")
    end
    if accepted then
      write_validation_stamp(res.sha, res.sizes, { unverified = true, lang = res.detected_lang })
      bw.ui.progress(2, 2, {
        en = "Game files ready for launch verification.",
        ru = "Файлы игры подготовлены к проверке при запуске.",
      })
      local info = edition_info_for(res.sha, true, res.detected_lang)
      show_completion_step(info, stats)
      return true
    end
    return false
  end

  if res.soa_status == "securom" then
    show_securom_step(true)
    return false
  end
  if res.soa_status == "protectcd" then
    show_protectcd_step(true)
    return false
  end

  local msg = format_validation_issue(res)
  local act = bw.ui.wizard_step({
    kind = "error",
    title = {
      en = "Verification Failed",
      ru = "Ошибка проверки файлов",
    },
    body = msg,
    actions = {
      { id = "retry", label = { en = "Choose another source", ru = "Выбрать другой источник" }, primary = true },
      { id = "exit", label = { en = "Exit", ru = "Выход" } },
    },
  })
  if act == "exit" then
    cancel_setup()
  end
  return false
end

local function extract_ig2_archive(setup_exe)
  bw.ui.log("Extracting Russobit-M IG2 archive: " .. tostring(setup_exe))
  bw.ui.progress(0, 1, {
    en = "Preparing Russobit-M disc archive...",
    ru = "Подготовка архива диска Руссобит-М...",
  })
  local stats, err = bw.unpack.ig2(setup_exe, exe_dir, {
    skip = IG2_SKIP_LIST,
    on_progress = make_progress_callback("Extracting", "Распаковка"),
  })
  if not stats then
    bw.ui.log("IG2 extraction failed: " .. tostring(err))
    local act = bw.ui.wizard_step({
      kind = "error",
      title = {
        en = "Extraction Failed",
        ru = "Ошибка распаковки",
      },
      body = {
        en = "Could not extract files from the selected installer: " .. tostring(err),
        ru = "Не удалось распаковать файлы из выбранного установщика: " .. tostring(err),
      },
      actions = {
        { id = "retry", label = { en = "Try again", ru = "Попробовать снова" }, primary = true },
        { id = "exit", label = { en = "Exit", ru = "Выход" } },
      },
    })
    if act == "exit" then
      cancel_setup()
    end
    return false
  end
  bw.ui.log(string.format("IG2 extraction finished: %d files, %d bytes, %d skipped",
    stats.files or 0, stats.bytes or 0, stats.skipped or 0))
  return finalize_after_extraction(stats, false)
end

local function copy_validated_game_dir(src_dir, unverified_accepted)
  if normalize_dir_key(src_dir) == normalize_dir_key(exe_dir) then
    return finalize_after_extraction(nil, unverified_accepted)
  end

  bw.ui.log("Copying clean v1.1.2.178 files from: " .. tostring(src_dir))
  bw.ui.progress(0, 1, {
    en = "Preparing to copy game files...",
    ru = "Подготовка к копированию файлов игры...",
  })
  local stats, err = bw.unpack.copy_dir(src_dir, exe_dir, {
    skip = COPY_DIR_SKIP_LIST,
    on_progress = make_progress_callback("Copying", "Копирование"),
  })
  if not stats then
    bw.ui.log("Directory copy failed: " .. tostring(err))
    local act = bw.ui.wizard_step({
      kind = "error",
      title = {
        en = "Copy Failed",
        ru = "Ошибка копирования",
      },
      body = {
        en = "Could not copy game files from the selected folder: " .. tostring(err),
        ru = "Не удалось скопировать файлы игры из выбранной папки: " .. tostring(err),
      },
      actions = {
        { id = "retry", label = { en = "Try again", ru = "Попробовать снова" }, primary = true },
        { id = "exit", label = { en = "Exit", ru = "Выход" } },
      },
    })
    if act == "exit" then
      cancel_setup()
    end
    return false
  end
  bw.ui.log(string.format("Directory copy finished: %d files, %d bytes, %d skipped",
    stats.files or 0, stats.bytes or 0, stats.skipped or 0))
  return finalize_after_extraction(stats, unverified_accepted)
end

local function handle_selected_game_folder(folder_path)
  bw.ui.progress(1, 2, {
    en = "Validating selected folder...",
    ru = "Проверка выбранной папки...",
  })
  local res = validate_game_dir(folder_path)
  if res.ok then
    return copy_validated_game_dir(folder_path, false)
  elseif res.is_unverified_compat then
    local act = show_unverified_112178_step(res, true)
    if act == "continue" then
      return copy_validated_game_dir(folder_path, true)
    end
    return false
  elseif res.soa_status == "securom" then
    show_securom_step(true)
    return false
  elseif res.soa_status == "protectcd" then
    show_protectcd_step(true)
    return false
  else
    local msg = format_validation_issue(res)
    local act = bw.ui.wizard_step({
      kind = "error",
      title = {
        en = "Selected Folder Is Not Compatible",
        ru = "Выбранная папка не подходит",
      },
      body = msg,
      actions = {
        { id = "back", label = { en = "Choose another source", ru = "Выбрать другой источник" }, primary = true },
        { id = "exit", label = { en = "Exit", ru = "Выход" } },
      },
    })
    if act == "exit" then
      cancel_setup()
    end
    return false
  end
end

local function run_setup_wizard()
  -- Path 1: Drop-in Validation when soa.exe already exists in exe_dir.
  local existing_soa = bw.fs.join(exe_dir, "soa.exe")
  if bw.fs.is_file(existing_soa) then
    bw.ui.progress(1, 2, {
      en = "Validating game files...",
      ru = "Проверка файлов игры...",
    })
    local res = validate_game_dir(exe_dir)
    if res.ok then
      write_validation_stamp(res.sha, res.sizes, { unverified = false, lang = res.detected_lang })
      bw.ui.progress(2, 2, {
        en = "Game files verified.",
        ru = "Файлы игры проверены.",
      })
      return
    elseif res.is_unverified_compat then
      local act = show_unverified_112178_step(res, false)
      if act == "continue" then
        write_validation_stamp(res.sha, res.sizes, { unverified = true, lang = res.detected_lang })
        bw.ui.progress(2, 2, {
          en = "Game files ready for launch verification.",
          ru = "Файлы игры подготовлены к проверке при запуске.",
        })
        return
      end
    elseif res.soa_status == "securom" then
      show_securom_step(false)
    elseif res.soa_status == "protectcd" then
      show_protectcd_step(false)
    else
      local msg = format_validation_issue(res)
      local act = bw.ui.wizard_step({
        kind = "error",
        title = {
          en = "Game Files Validation Failed",
          ru = "Проверка файлов игры не пройдена",
        },
        body = msg,
        actions = {
          { id = "extract", label = { en = "Install from disc or folder", ru = "Установить с диска или из папки" }, primary = true },
          { id = "exit", label = { en = "Exit", ru = "Выход" } },
        },
      })
      if act == "exit" then
        cancel_setup()
      end
    end
  end

  -- Path 2: Guided Clean Extraction Loop (no registry or HDD scanning).
  while true do
    local cd_path, cd_setup, cd_label = find_ig2_cdrom()
    local action

    if cd_path and cd_setup then
      local drive_desc = cd_path
      if cd_label ~= "" then
        drive_desc = string.format("%s (%s)", cd_path, cd_label)
      end
      action = bw.ui.wizard_step({
        kind = "info",
        poll_drives = true,
        title = {
          en = "Russobit-M Disc Detected",
          ru = "Обнаружен диск Руссобит-М",
        },
        body = {
          en = string.format(
            "Found licensed Russobit-M Soldiers of Anarchy v1.1.2.178 disc in %s. Files will be extracted directly in userspace without running the legacy installer, copy-protection drivers, or requiring administrator rights.",
            drive_desc
          ),
          ru = string.format(
            "Обнаружен лицензионный диск Руссобит-М «Солдаты анархии» v1.1.2.178 в приводе %s. Файлы будут безопасно распакованы напрямую без запуска старого установщика, драйверов защиты и прав администратора.",
            drive_desc
          ),
        },
        status = {
          en = "Ready to extract from " .. cd_path,
          ru = "Готово к распаковке с диска " .. cd_path,
        },
        actions = {
          { id = "extract_disc", label = { en = "Extract from " .. cd_path, ru = "Распаковать с " .. cd_path }, primary = true },
          { id = "pick_file", label = { en = "Select installer setup.exe...", ru = "Выбрать установщик setup.exe..." } },
          { id = "pick_folder", label = { en = "Select game/disc folder...", ru = "Выбрать папку игры или диска..." } },
          { id = "exit", label = { en = "Exit", ru = "Выход" } },
        },
      })
    else
      action = bw.ui.wizard_step({
        kind = "info",
        poll_drives = true,
        title = {
          en = "Game Files Required",
          ru = "Требуются файлы игры",
        },
        body = {
          en = "Game files not found. Insert your licensed Russobit-M disc (or mount a backup disc image in Windows) for automatic extraction, or select setup.exe / an already installed clean v1.1.2.178 folder (recommended for English v1.1.2.178, since original Western discs carry SecuROM / ProtectCD protection).",
          ru = "Файлы игры не найдены. Вставьте лицензионный диск Руссобит-М (или смонтируйте его резервный образ в Windows): лаунчер обнаружит привод автоматически. Для английской версии v1.1.2.178 выберите папку с уже установленной рабочей игрой.",
        },
        status = {
          en = "Waiting for disc in drive...",
          ru = "Ожидание диска в приводе...",
        },
        actions = {
          { id = "pick_file", label = { en = "Select installer setup.exe...", ru = "Выбрать установщик setup.exe..." }, primary = true },
          { id = "pick_folder", label = { en = "Select game/disc folder...", ru = "Выбрать папку игры или диска..." } },
          { id = "exit", label = { en = "Exit", ru = "Выход" } },
        },
      })
    end

    if action == "__drives_changed__" then
      -- Refresh optical drive detection on next loop iteration.
    elseif action == "exit" then
      cancel_setup()
    elseif action == "extract_disc" and cd_setup then
      if extract_ig2_archive(cd_setup) then
        return
      end
    elseif action == "pick_file" then
      local picked = bw.ui.pick_file(
        {
          en = "Select Soldiers of Anarchy installer (setup.exe)",
          ru = "Выберите установщик «Солдаты анархии» (setup.exe)",
        },
        {
          { name = "Installer (setup.exe)", extensions = { "exe" } },
        }
      )
      if picked then
        if bw.unpack.is_ig2(picked) then
          if extract_ig2_archive(picked) then
            return
          end
        else
          local act = bw.ui.wizard_step({
            kind = "warning",
            title = {
              en = "Unsupported Installer File",
              ru = "Неподдерживаемый файл установщика",
            },
            body = {
              en = "The selected file is not a supported Russobit-M InstallGenerator 2 (setup.exe) archive. Select setup.exe from the Russobit-M disc, or choose an installed v1.1.2.178 folder instead.",
              ru = "Выбранный файл не является поддерживаемым архивом установщика Руссобит-М InstallGenerator 2 (setup.exe). Выберите setup.exe с диска Руссобит-М или укажите папку с установленной игрой v1.1.2.178.",
            },
            actions = {
              { id = "back", label = { en = "Back", ru = "Назад" }, primary = true },
              { id = "exit", label = { en = "Exit", ru = "Выход" } },
            },
          })
          if act == "exit" then
            cancel_setup()
          end
        end
      end
    elseif action == "pick_folder" then
      local picked = bw.ui.pick_folder({
        en = "Select Soldiers of Anarchy disc or installed v1.1.2.178 folder",
        ru = "Выберите папку с диском или установленной игрой v1.1.2.178",
      })
      if picked then
        local picked_setup = bw.fs.join(picked, "setup.exe")
        local picked_soa = bw.fs.join(picked, "soa.exe")
        local nested_dir = bw.fs.join(picked, "Program Files", "Silver Style Entertainment", "Soldiers of Anarchy")
        local nested_soa = bw.fs.join(nested_dir, "soa.exe")

        if bw.fs.is_file(picked_setup) and bw.unpack.is_ig2(picked_setup) then
          if extract_ig2_archive(picked_setup) then
            return
          end
        elseif bw.fs.is_file(picked_soa) then
          if handle_selected_game_folder(picked) then
            return
          end
        elseif bw.fs.is_file(nested_soa) then
          if handle_selected_game_folder(nested_dir) then
            return
          end
        else
          local act = bw.ui.wizard_step({
            kind = "warning",
            title = {
              en = "Game Files Not Found",
              ru = "Файлы игры не найдены",
            },
            body = {
              en = "Selected folder does not contain a supported Soldiers of Anarchy disc or v1.1.2.178 installation.",
              ru = "В выбранной папке не найден поддерживаемый диск «Солдаты анархии» или установленная версия v1.1.2.178.",
            },
            actions = {
              { id = "back", label = { en = "Choose another folder", ru = "Выбрать другую папку" }, primary = true },
              { id = "exit", label = { en = "Exit", ru = "Выход" } },
            },
          })
          if act == "exit" then
            cancel_setup()
          end
        end
      end
    end
  end
end

-- Case-insensitive INI helpers so hand-edited soa_bw.ini files stay intact.
local function find_section_key(ini, target_sec)
  if type(ini) ~= "table" then return nil end
  local low = string.lower(target_sec)
  for k, v in pairs(ini) do
    if type(k) == "string" and type(v) == "table" and string.lower(k) == low then
      return k
    end
  end
  return nil
end

local function ini_get(ini, sec, key)
  local sk = find_section_key(ini, sec)
  if not sk then return nil end
  local tbl = ini[sk]
  local low = string.lower(key)
  for k, v in pairs(tbl) do
    if type(k) == "string" and string.lower(k) == low then
      return tostring(v)
    end
  end
  return nil
end

local function ini_set(ini, sec, key, value)
  local sk = find_section_key(ini, sec)
  local tbl
  if sk then
    tbl = ini[sk]
    if sk ~= sec then
      ini[sk] = nil
      ini[sec] = tbl
    end
  else
    tbl = {}
    ini[sec] = tbl
  end

  local low = string.lower(key)
  local stale = {}
  for k in pairs(tbl) do
    if type(k) == "string" and string.lower(k) == low and k ~= key then
      stale[#stale + 1] = k
    end
  end
  for i = 1, #stale do
    tbl[stale[i]] = nil
  end
  tbl[key] = tostring(value)
end

local function parse_bool(raw, fallback)
  if raw == nil then return fallback end
  local low = string.lower(tostring(raw))
  if low == "1" or low == "true" or low == "yes" or low == "on" then return true end
  if low == "0" or low == "false" or low == "no" or low == "off" then return false end
  return fallback
end

local function parse_resolution_pair(val)
  if type(val) ~= "string" then return 0, 0 end
  local w, h = string.match(val, "^(%d+)x(%d+)$")
  w = tonumber(w)
  h = tonumber(h)
  if w and h and w >= 640 and h >= 480 and w <= 16384 and h <= 16384 then
    return math.floor(w), math.floor(h)
  end
  return 0, 0
end

local function build_resolution_options()
  local seen = {}
  local pairs_list = {}

  local function add_res(w, h)
    w = tonumber(w)
    h = tonumber(h)
    if not w or not h then return end
    w = math.floor(w)
    h = math.floor(h)
    if w < 640 or h < 480 or w > 16384 or h > 16384 then return end
    local key = string.format("%dx%d", w, h)
    if not seen[key] then
      seen[key] = true
      pairs_list[#pairs_list + 1] = { w = w, h = h, key = key }
    end
  end

  local monitors = bw.env.monitors()
  if type(monitors) == "table" then
    local primary = monitors[1]
    for i = 1, #monitors do
      if monitors[i] and monitors[i].primary then
        primary = monitors[i]
        break
      end
    end
    if primary then
      add_res(primary.width, primary.height)
      if type(primary.resolutions) == "table" then
        for i = 1, #primary.resolutions do
          local r = primary.resolutions[i]
          if r then
            add_res(r.width, r.height)
          end
        end
      end
    end
  end

  local fallbacks = {
    { 3840, 2160 },
    { 3440, 1440 },
    { 2560, 1440 },
    { 1920, 1200 },
    { 1920, 1080 },
    { 1680, 1050 },
    { 1600, 900 },
    { 1440, 900 },
    { 1280, 800 },
    { 1280, 720 },
    { 1024, 768 },
    { 800, 600 },
  }
  for i = 1, #fallbacks do
    add_res(fallbacks[i][1], fallbacks[i][2])
  end

  -- Include any custom resolution already written to soa_bw.ini.
  local existing_ini = bw.config.read_ini(ini_path)
  if existing_ini then
    local rw = tonumber(ini_get(existing_ini, "Display", "ResolutionWidth"))
    local rh = tonumber(ini_get(existing_ini, "Display", "ResolutionHeight"))
    if rw and rh and rw >= 640 and rh >= 480 then
      add_res(rw, rh)
    end
  end

  table.sort(pairs_list, function(a, b)
    if a.w ~= b.w then return a.w > b.w end
    return a.h > b.h
  end)

  local options = {
    {
      value = "auto",
      label = { en = "Auto (Desktop)", ru = "Авто (экран)" },
    },
  }
  for i = 1, #pairs_list do
    local item = pairs_list[i]
    options[#options + 1] = {
      value = item.key,
      label = item.key,
    }
  end
  return options
end

local function parse_max_fps(raw)
  if raw == nil then return nil end
  local int_str = string.match(tostring(raw), "^%s*([+-]?%d+)%s*$")
  local n = int_str and tonumber(int_str) or nil
  if n == nil then return nil end
  if n < 0 then
    n = 0
  elseif n > 500 then
    n = 500
  end
  return math.floor(n)
end

local function build_max_fps_options()
  local seen = {}
  local fps_values = {}

  local function add_fps(v)
    if v and v > 0 and v <= 500 and not seen[v] then
      seen[v] = true
      fps_values[#fps_values + 1] = v
    end
  end

  local presets = { 60, 90, 120, 144, 165, 240 }
  for i = 1, #presets do
    add_fps(presets[i])
  end

  -- Preserve any custom hand-edited MaxFps value already written to soa_bw.ini.
  local existing_ini = bw.config.read_ini(ini_path)
  if existing_ini then
    local custom_fps = parse_max_fps(ini_get(existing_ini, "Graphics", "MaxFps"))
    if custom_fps and custom_fps > 0 then
      add_fps(custom_fps)
    end
  end

  table.sort(fps_values)

  local options = {
    { value = "0", label = { en = "Uncapped", ru = "Без лимита" } },
  }
  for i = 1, #fps_values do
    local s = tostring(fps_values[i])
    options[#options + 1] = {
      value = s,
      label = s .. " FPS",
    }
  end
  return options
end

local function write_settings_to_ini(values, reset_all)
  local ini = reset_all and {} or (bw.config.read_ini(ini_path) or {})

  -- Ensure core compatibility flags are present if creating soa_bw.ini from scratch
  -- or resetting non-UI INI overrides back to clean defaults.
  if ini_get(ini, "General", "Enabled") == nil then
    ini_set(ini, "General", "Enabled", "1")
  end
  if ini_get(ini, "General", "LiveLog") == nil then
    ini_set(ini, "General", "LiveLog", "1")
  end
  if reset_all then
    ini_set(ini, "General", "LogVerbose", "0")
  end
  if ini_get(ini, "Display", "KeepFocus") == nil then
    ini_set(ini, "Display", "KeepFocus", "1")
  end
  if ini_get(ini, "Display", "FixRefusedFrames") == nil then
    ini_set(ini, "Display", "FixRefusedFrames", "1")
  end
  if ini_get(ini, "Display", "WidescreenHud") == nil then
    ini_set(ini, "Display", "WidescreenHud", "1")
  end
  if ini_get(ini, "QoL", "FixMissingSounds") == nil then
    ini_set(ini, "QoL", "FixMissingSounds", "1")
  end
  if ini_get(ini, "QoL", "FixMission5bVoice") == nil then
    ini_set(ini, "QoL", "FixMission5bVoice", "1")
  end

  if reset_all then
    ini_set(ini, "Graphics", "SsaoStrength", "0.55")
    ini_set(ini, "Graphics", "DynamicLightIntensity", "1.0")
    ini_set(ini, "Graphics", "VfxWeather", "1")
    ini_set(ini, "Controls", "LootHighlightKey", "18")
    ini_set(ini, "Camera", "CameraMinHeight", "1.5")
    ini_set(ini, "Camera", "CameraMaxHeight", "150.0")
    ini_set(ini, "Camera", "CameraFixZoomDrift", "1")
    ini_set(ini, "Camera", "CameraFastMultiplier", "5.0")
    ini_set(ini, "Pathfinding", "RouterStepsPerTick", "16")
    ini_set(ini, "Pathfinding", "MaxJobsPerTick", "4")
    ini_set(ini, "Pathfinding", "FixNodeDropBug", "1")
    ini_set(ini, "Pathfinding", "SmartAStar", "1")
    ini_set(ini, "Pathfinding", "VehicleWaitTimeoutMs", "2000")
    ini_set(ini, "Pathfinding", "DeadlockStagger", "1")
    ini_set(ini, "Pathfinding", "AntiOscillation", "1")
    ini_set(ini, "Pathfinding", "InfantryYieldRetries", "2")
    ini_set(ini, "Terrain", "GrassBlastCutout", "1")
    ini_set(ini, "Terrain", "GrassBlastRadiusScale", "1.0")
    ini_set(ini, "Terrain", "TerrainScorchStrength", "0.45")
    ini_set(ini, "Terrain", "BlastPersistence", "1")
    ini_set(ini, "Terrain", "BlastDebugLog", "0")
  end

  -- Display tab
  local dm = tostring(values.display_mode or "borderless")
  if dm ~= "borderless" and dm ~= "windowed" and dm ~= "fullscreen" then
    dm = "borderless"
  end
  ini_set(ini, "Display", "DisplayMode", dm)

  local res_val = tostring(values.resolution or "auto")
  if res_val == "auto" then
    ini_set(ini, "Display", "ResolutionWidth", "0")
    ini_set(ini, "Display", "ResolutionHeight", "0")
  else
    local rw, rh = parse_resolution_pair(res_val)
    ini_set(ini, "Display", "ResolutionWidth", tostring(rw))
    ini_set(ini, "Display", "ResolutionHeight", tostring(rh))
  end

  local hs = tostring(values.hud_scale or "large")
  if hs ~= "large" and hs ~= "medium" and hs ~= "small" and hs ~= "native" then
    hs = "large"
  end
  ini_set(ini, "Display", "HudScale", hs)

  ini_set(ini, "Renderer", "VSync", values.vsync and "1" or "0")

  local max_fps = parse_max_fps(values.max_fps) or 0
  ini_set(ini, "Graphics", "MaxFps", tostring(max_fps))

  -- Graphics tab
  local sh = tostring(values.shadows or "4096")
  if sh == "off" then
    ini_set(ini, "Shadows", "Enabled", "0")
  else
    ini_set(ini, "Shadows", "Enabled", "1")
    if sh ~= "1024" and sh ~= "2048" and sh ~= "4096" then
      sh = "4096"
    end
    ini_set(ini, "Shadows", "Resolution", sh)
  end

  ini_set(ini, "Graphics", "HdContent", values.hd_content and "1" or "0")
  ini_set(ini, "Graphics", "VfxOverhaul", values.vfx_overhaul and "1" or "0")
  ini_set(ini, "Graphics", "Ssao", values.ssao and "1" or "0")
  ini_set(ini, "Graphics", "DynamicLights", values.dynamic_lights and "1" or "0")
  ini_set(ini, "Graphics", "Fxaa", values.fxaa and "1" or "0")
  ini_set(ini, "Terrain", "MicroDetail", values.terrain_detail and "1" or "0")

  local gq = tostring(values.grass_quality or "3")
  if gq ~= "0" and gq ~= "1" and gq ~= "2" and gq ~= "3" then
    gq = "3"
  end
  ini_set(ini, "Terrain", "GrassQuality", gq)

  ini_set(ini, "Graphics", "AdaptiveFog", values.adaptive_fog and "1" or "0")
  ini_set(ini, "Graphics", "ObjectLod", values.object_lod and "1" or "0")
  ini_set(ini, "Graphics", "TerrainLod", values.terrain_lod and "1" or "0")

  -- Gameplay tab
  local cp = tostring(values.control_preset or "modern")
  if cp ~= "modern" and cp ~= "classic" then
    cp = "modern"
  end
  ini_set(ini, "Controls", "ControlPreset", cp)
  ini_set(ini, "QoL", "ActivePause", values.active_pause and "1" or "0")
  ini_set(ini, "QoL", "ActivePauseShowRoutes", values.active_pause_show_routes and "1" or "0")
  ini_set(ini, "Pathfinding", "Enabled", values.pathfinding and "1" or "0")
  ini_set(ini, "Controls", "LootHighlight", values.loot_highlight and "1" or "0")
  ini_set(ini, "Camera", "CameraExpandLimits", values.camera_limits and "1" or "0")

  local vm = tostring(values.video_mode or "fit")
  if vm == "skip" then
    ini_set(ini, "QoL", "SkipIntro", "1")
    ini_set(ini, "Display", "VideoScaling", "fit")
  elseif vm == "center" then
    ini_set(ini, "QoL", "SkipIntro", "0")
    ini_set(ini, "Display", "VideoScaling", "center")
  else
    ini_set(ini, "QoL", "SkipIntro", "0")
    ini_set(ini, "Display", "VideoScaling", "fit")
  end

  local ok, err = bw.config.write_ini(ini_path, ini)
  if not ok then
    bw.ui.log("Failed to write soa_bw.ini: " .. tostring(err))
  end
end

local function load_settings_from_ini(defaults)
  local out = {}
  for k, v in pairs(defaults) do
    out[k] = v
  end

  local ini = bw.config.read_ini(ini_path)
  if not ini then
    return out
  end

  -- Display tab
  local dm = ini_get(ini, "Display", "DisplayMode")
  if dm then
    local low = string.lower(dm)
    if low == "borderless" or low == "windowed" or low == "fullscreen" then
      out.display_mode = low
    end
  end

  local rw = tonumber(ini_get(ini, "Display", "ResolutionWidth"))
  local rh = tonumber(ini_get(ini, "Display", "ResolutionHeight"))
  if rw and rh and rw >= 640 and rh >= 480 and rw <= 16384 and rh <= 16384 then
    out.resolution = string.format("%dx%d", math.floor(rw), math.floor(rh))
  else
    out.resolution = "auto"
  end

  local hs = ini_get(ini, "Display", "HudScale")
  if hs then
    local low = string.lower(hs)
    if low == "large" or low == "medium" or low == "small" or low == "native" then
      out.hud_scale = low
    end
  end

  out.vsync = parse_bool(ini_get(ini, "Renderer", "VSync"), out.vsync)

  local fps_val = parse_max_fps(ini_get(ini, "Graphics", "MaxFps"))
  if fps_val ~= nil then
    out.max_fps = tostring(fps_val)
  end

  -- Graphics tab
  local sh_en = parse_bool(ini_get(ini, "Shadows", "Enabled"), true)
  if not sh_en then
    out.shadows = "off"
  else
    local sh_res = tonumber(ini_get(ini, "Shadows", "Resolution"))
    if sh_res and sh_res <= 1024 then
      out.shadows = "1024"
    elseif sh_res and sh_res <= 2048 then
      out.shadows = "2048"
    else
      out.shadows = "4096"
    end
  end

  out.hd_content = parse_bool(ini_get(ini, "Graphics", "HdContent"), out.hd_content)
  out.vfx_overhaul = parse_bool(ini_get(ini, "Graphics", "VfxOverhaul"), out.vfx_overhaul)
  out.ssao = parse_bool(ini_get(ini, "Graphics", "Ssao"), out.ssao)
  out.dynamic_lights = parse_bool(ini_get(ini, "Graphics", "DynamicLights"), out.dynamic_lights)
  out.fxaa = parse_bool(ini_get(ini, "Graphics", "Fxaa"), out.fxaa)
  out.terrain_detail = parse_bool(ini_get(ini, "Terrain", "MicroDetail"), out.terrain_detail)

  local gq_raw = ini_get(ini, "Terrain", "GrassQuality")
  if gq_raw ~= nil then
    local gq_int = string.match(gq_raw, "^%s*([+-]?%d+)%s*$")
    local gq_num = gq_int and tonumber(gq_int) or nil
    if gq_num ~= nil then
      if gq_num < 0 then
        gq_num = 0
      elseif gq_num > 3 then
        gq_num = 3
      end
      out.grass_quality = tostring(math.floor(gq_num))
    end
  end

  out.adaptive_fog = parse_bool(ini_get(ini, "Graphics", "AdaptiveFog"), out.adaptive_fog)
  out.object_lod = parse_bool(ini_get(ini, "Graphics", "ObjectLod"), out.object_lod)
  out.terrain_lod = parse_bool(ini_get(ini, "Graphics", "TerrainLod"), out.terrain_lod)

  -- Gameplay tab
  local cp = ini_get(ini, "Controls", "ControlPreset")
  if cp then
    local low = string.lower(cp)
    if low == "modern" or low == "classic" then
      out.control_preset = low
    end
  end
  out.active_pause = parse_bool(ini_get(ini, "QoL", "ActivePause"), out.active_pause)
  out.active_pause_show_routes = parse_bool(ini_get(ini, "QoL", "ActivePauseShowRoutes"), out.active_pause_show_routes)
  out.pathfinding = parse_bool(ini_get(ini, "Pathfinding", "Enabled"), out.pathfinding)
  out.loot_highlight = parse_bool(ini_get(ini, "Controls", "LootHighlight"), out.loot_highlight)
  out.camera_limits = parse_bool(ini_get(ini, "Camera", "CameraExpandLimits"), out.camera_limits)

  local skip_intro = parse_bool(ini_get(ini, "QoL", "SkipIntro"), false)
  if skip_intro then
    out.video_mode = "skip"
  else
    local vs = ini_get(ini, "Display", "VideoScaling")
    if vs then
      local low = string.lower(vs)
      if low == "center" or low == "centered" or low == "native" then
        out.video_mode = "center"
      else
        out.video_mode = "fit"
      end
    end
  end

  return out
end

local function load_achievements_view()
  local catalog_path = bw.fs.join(script_dir, ACHIEVEMENTS_CATALOG_FILE)
  local catalog_json = bw.fs.is_file(catalog_path) and bw.config.read_json(catalog_path) or nil
  if type(catalog_json) ~= "table" or type(catalog_json.achievements) ~= "table" then
    bw.ui.log("achievements: catalog missing or invalid at " .. tostring(catalog_path))
    return { unlocked = 0, total = 0, items = {} }
  end

  local state_map = {}
  local profile_dir = bw.env.profile_dir(ACHIEVEMENTS_GAME_ID)
  if type(profile_dir) == "string" and profile_dir ~= "" then
    local state_path = bw.fs.join(profile_dir, ACHIEVEMENTS_STATE_FILE)
    if bw.fs.is_file(state_path) then
      local state_json = bw.config.read_json(state_path)
      if type(state_json) == "table" and type(state_json.achievements) == "table" then
        state_map = state_json.achievements
      end
    end
  end

  local has_atlas = bw.fs.is_file(bw.fs.join(script_dir, ACHIEVEMENTS_ATLAS_FILE))
  local items = {}
  local unlocked_total = 0

  local general_fallback_tag = { en = "General", ru = "Общие" }

  for i = 1, #catalog_json.achievements do
    local entry = catalog_json.achievements[i]
    if type(entry) == "table" and type(entry.id) == "string" and entry.id ~= "" then
      local rec = type(state_map[entry.id]) == "table" and state_map[entry.id] or nil
      local unlocked = (rec ~= nil and rec.unlocked == true)
      if unlocked then
        unlocked_total = unlocked_total + 1
      end

      local progress_max = tonumber(entry.progress_max) or 1
      if progress_max < 1 then
        progress_max = 1
      else
        progress_max = math.floor(progress_max)
      end

      local progress = (rec ~= nil and tonumber(rec.progress)) or 0
      if progress < 0 then
        progress = 0
      else
        progress = math.floor(progress)
      end
      if unlocked and progress < progress_max then
        progress = progress_max
      elseif progress > progress_max then
        progress = progress_max
      end

      local unlocked_at = nil
      if unlocked and rec ~= nil then
        local ts = tonumber(rec.unlocked_at)
        if ts and ts > 0 then
          unlocked_at = math.floor(ts)
        elseif type(rec.unlocked_at) == "string" and rec.unlocked_at ~= "" then
          unlocked_at = rec.unlocked_at
        end
      end

      local cat = (entry.category == "missions") and "missions" or "general"
      local item_tabs = { "all", cat }
      if unlocked then
        item_tabs[#item_tabs + 1] = "unlocked"
      end

      local tag = nil
      if type(entry.mission_label_en) == "string" and entry.mission_label_en ~= "" then
        tag = {
          en = entry.mission_label_en,
          ru = (type(entry.mission_label_ru) == "string" and entry.mission_label_ru ~= "")
            and entry.mission_label_ru
            or entry.mission_label_en,
        }
      else
        tag = general_fallback_tag
      end

      local icon = nil
      if has_atlas and type(entry.icon_index) == "number" and entry.icon_index >= 0 then
        local icon_idx = math.floor(entry.icon_index)
        local col = icon_idx % ACHIEVEMENTS_ATLAS_COLS
        local row = math.floor(icon_idx / ACHIEVEMENTS_ATLAS_COLS)
          + (unlocked and 0 or ACHIEVEMENTS_ATLAS_LOCKED_ROW_OFFSET)
        icon = {
          atlas = ACHIEVEMENTS_ATLAS_FILE,
          x = col * ACHIEVEMENTS_ATLAS_CELL_PX,
          y = row * ACHIEVEMENTS_ATLAS_CELL_PX,
          w = ACHIEVEMENTS_ATLAS_CELL_PX,
          h = ACHIEVEMENTS_ATLAS_CELL_PX,
        }
      end

      items[#items + 1] = {
        id = entry.id,
        title = {
          en = entry.title_en or entry.id,
          ru = entry.title_ru or entry.title_en or entry.id,
        },
        desc = {
          en = entry.hint_en or "",
          ru = entry.hint_ru or entry.hint_en or "",
        },
        tag = tag,
        tabs = item_tabs,
        unlocked = unlocked,
        unlocked_at = unlocked_at,
        progress = progress,
        max = progress_max,
        icon = icon,
      }
    end
  end

  return {
    unlocked = unlocked_total,
    total = #items,
    items = items,
  }
end

return {
  id = "soldiers-of-anarchy-bw",
  title = {
    en = "SOLDIERS OF ANARCHY",
    ru = "СОЛДАТЫ АНАРХИИ",
  },
  window_title = "Soldiers of Anarchy: Basov Works",
  version = "1.0.0",

  detect_lang = function()
    return inspect_installed_edition().lang
  end,

  backdrop = "backdrop.jpg",
  news = true,
  autostart_option = false,
  beta = true,
  beta_url = "https://github.com/GamesDevProjects/SoldiersOfAnarchy-BW/issues",

  update = {
    repo = "GamesDevProjects/SoldiersOfAnarchy-BW",
    asset = {
      windows = "SoldiersOfAnarchy-BW-*-windows-x86.zip",
    },
    install_root = ".",
    preserve = {
      "soa_bw.ini",
      "bw_launcher/.bw_validated_v1.json",
      "SaveGames/",
      "Multiplayer/",
      "dgVoodoo.conf",
      "soa_bw.log",
      "soa_bw_dx7.log",
    },
  },

  about = {
    edition = function()
      local info = inspect_installed_edition()
      if bw.env.lang() == "ru" then
        return info.edition_ru
      end
      return info.edition_en
    end,
    description = {
      en = {
        "Clean-room restoration by Alexander Basov's workshop (Basov Works). Runs directly on top of your retail Soldiers of Anarchy v1.1.2.178 installation (English or Russian Russobit-M) without modifying original files on disk.",
        "Includes a native Direct3D 11 renderer with cascaded shadows, dynamic lighting, SSAO, FXAA, terrain micro-detail, and procedural 3D grass, plus widescreen HUD support, Smart A* pathfinding, tactical active pause, modern WASD controls, and original sound/voice bug fixes.",
      },
      ru = {
        "Чистая реставрация от мастерской Александра Басова (Basov Works). Работает напрямую поверх установленной копии Soldiers of Anarchy v1.1.2.178 (русской версии Руссобит-М или английской) без изменения исходных файлов на диске.",
        "Включает собственный рендер Direct3D 11 с каскадными тенями, динамическим освещением, SSAO, FXAA, микродетализацией ландшафта и процедурной 3D-травой, поддержку широких экранов, новый поиск пути Smart A*, тактическую активную паузу, современное управление WASD и исправления пропавших звуков и реплик.",
      },
    },
  },

  modes = {
    {
      id = "original",
      label = { en = "Soldiers of Anarchy", ru = "Солдаты анархии" },
      badge = "BW ORIGINAL",
      style = "amber",
      primary = true,
      hint = {
        en = "Original 2002 gameplay with Direct3D 11 renderer, widescreen HUD, and quality-of-life fixes",
        ru = "Оригинальная игра 2002 года с рендером Direct3D 11, широким экраном и техническими улучшениями",
      },
      description = {
        en = "Preserves the original 2002 campaign, balance, and savegame compatibility while upgrading graphics, widescreen support, pathfinding, and controls for modern Windows.",
        ru = "Сохраняет оригинальную кампанию 2002 года, баланс и полную совместимость сохранений, обновляя графику, поддержку широких экранов, поиск пути и управление под современную Windows.",
      },
      features = {
        en = {
          "Native Direct3D 11 renderer with cascaded shadows, SSAO, dynamic lighting, terrain micro-detail, procedural 3D grass, and FXAA",
          "Unstretched widescreen HUD with centered 4:3 classic menus, borderless window, and auto resolution",
          "Single-player Smart A* pathfinding and cooperative deadlock breaking for squads and vehicles",
          "Tactical active pause, expanded camera zoom, modern WASD preset, Alt loot highlight, achievements, and restored audio",
        },
        ru = {
          "Нативный рендер Direct3D 11: каскадные тени, SSAO, динамический свет, детализация земли, 3D-трава и FXAA",
          "Широкоформатный HUD без растяжения, центрированные 4:3 меню, окно без рамки и авторазрешение",
          "Новый поиск пути Smart A* и разводка пробок техники и пехоты в одиночной игре",
          "Тактическая активная пауза, расширенная камера, WASD-управление, подсветка лута по Alt, достижения и фиксы звука",
        },
      },
    },
  },

  achievements = {
    id = "achievements",
    label = { en = "Achievements", ru = "Достижения" },
    title = { en = "Achievements", ru = "Достижения" },
    hint = {
      en = "View all 24 achievements, hints, and unlock progress.",
      ru = "Просмотр 24 достижений, подсказок и прогресса открытия.",
    },
    empty_text = {
      en = "No achievements in this category yet.",
      ru = "В этой категории пока нет достижений.",
    },
    tabs = {
      { id = "all",      label = { en = "All",      ru = "Все"      } },
      { id = "missions", label = { en = "Missions", ru = "Миссии"   } },
      { id = "general",  label = { en = "General",  ru = "Общие"    } },
      { id = "unlocked", label = { en = "Unlocked", ru = "Открытые" } },
    },
    load = function()
      return load_achievements_view()
    end,
  },

  settings = {
    tabs = {
      {
        id = "display",
        label = { en = "Display", ru = "Экран" },
        rows = {
          {
            id = "display_mode",
            kind = "selector",
            label = { en = "Display Mode", ru = "Режим экрана" },
            desc = {
              en = "Borderless fills the screen and switches windows instantly without minimizing.",
              ru = "Окно без рамки занимает весь экран и мгновенно переключается по Alt+Tab без сворачивания.",
            },
            default = "borderless",
            options = {
              { value = "borderless", label = { en = "Borderless", ru = "Без рамки" } },
              { value = "windowed",   label = { en = "Windowed",   ru = "Оконный" } },
              { value = "fullscreen", label = { en = "Fullscreen", ru = "Полный экран" } },
            },
          },
          {
            id = "resolution",
            kind = "selector",
            label = { en = "Resolution", ru = "Разрешение" },
            desc = {
              en = "Auto matches your desktop resolution automatically on every launch.",
              ru = "Авто автоматически подстраивает разрешение игры под ваш рабочий стол при каждом запуске.",
            },
            default = "auto",
            options = build_resolution_options(),
          },
          {
            id = "hud_scale",
            kind = "selector",
            label = { en = "HUD Scale", ru = "Масштаб HUD" },
            desc = {
              en = "Controls mission interface size on widescreen monitors without stretching.",
              ru = "Задаёт размер боевого интерфейса на широких мониторах без искажения пропорций.",
            },
            default = "large",
            options = {
              { value = "large",  label = { en = "Large",   ru = "Крупный" } },
              { value = "medium", label = { en = "Medium",  ru = "Средний" } },
              { value = "small",  label = { en = "Compact", ru = "Компактный" } },
              { value = "native", label = { en = "Small",   ru = "Мелкий" } },
            },
          },
          {
            id = "vsync",
            kind = "toggle",
            label = { en = "VSync", ru = "Вертикальная синхронизация" },
            desc = {
              en = "Synchronizes frames with monitor refresh rate to prevent tearing.",
              ru = "Синхронизирует вывод кадров с частотой монитора и убирает разрывы изображения.",
            },
            default = true,
          },
          {
            id = "max_fps",
            kind = "selector",
            label = { en = "Frame Rate Limit", ru = "Ограничение FPS" },
            desc = {
              en = "Optional frame pacer cap to keep GPU load and frame times steady.",
              ru = "Необязательный ограничитель частоты кадров для ровного фреймтайма и снижения нагрузки на GPU.",
            },
            default = "0",
            options = build_max_fps_options(),
          },
        },
      },
      {
        id = "graphics",
        label = { en = "Graphics", ru = "Графика" },
        rows = {
          {
            id = "hd_content",
            kind = "toggle",
            label = { en = "HD Content", ru = "HD контент" },
            desc = {
              en = "Enables high-resolution PBR textures, models, and terrain upgrades from bw_assets.",
              ru = "Включает HD-текстуры с PBR-материалами, обновлённые модели и улучшения ландшафта.",
            },
            default = true,
          },
          {
            id = "shadows",
            kind = "selector",
            label = { en = "Dynamic Shadows", ru = "Динамические тени" },
            desc = {
              en = "3-cascade real-time soft shadows across terrain, vehicles, soldiers, and trees.",
              ru = "Мягкие 3-каскадные тени в реальном времени от техники, бойцов, зданий и деревьев.",
            },
            default = "4096",
            options = {
              { value = "off",  label = { en = "Off (Original)", ru = "Выкл (оригинал)" } },
              { value = "1024", label = { en = "Medium (1024)",  ru = "Средние (1024)" } },
              { value = "2048", label = { en = "High (2048)",    ru = "Высокие (2048)" } },
              { value = "4096", label = { en = "Ultra (4096)",   ru = "Ультра (4096)" } },
            },
          },
          {
            id = "ssao",
            kind = "toggle",
            label = { en = "Ambient Occlusion (SSAO)", ru = "Затенение контактов (SSAO)" },
            desc = {
              en = "Adds subtle contact shadows under vehicles, walls, and terrain creases.",
              ru = "Добавляет мягкое контактное затенение под техникой, стенами и в складках рельефа.",
            },
            default = true,
          },
          {
            id = "dynamic_lights",
            kind = "toggle",
            label = { en = "Dynamic Lighting", ru = "Динамическое освещение" },
            desc = {
              en = "Real-time point lighting from explosions, fires, muzzle flashes, and flares.",
              ru = "Динамический свет на земле и объектах от взрывов, огня, вспышек выстрелов и фонарей.",
            },
            default = true,
          },
          {
            id = "vfx_overhaul",
            kind = "toggle",
            label = { en = "Modern VFX Overhaul", ru = "Обновлённые спецэффекты" },
            desc = {
              en = "Replaces 2002 explosions, fire, smoke, tracers, and impacts with volumetric soft particles, selective bloom, and heat haze.",
              ru = "Заменяет взрывы, огонь, дым, трассеры и попадания 2002 года на объёмные мягкие частицы, свечение и тепловое искажение.",
            },
            default = true,
          },
          {
            id = "fxaa",
            kind = "toggle",
            label = { en = "Anti-Aliasing (FXAA)", ru = "Сглаживание (FXAA)" },
            desc = {
              en = "Smooths jagged 3D edges while keeping interface text and icons razor sharp.",
              ru = "Сглаживает лесенки в 3D-сцене, не размывая шрифты и иконки интерфейса.",
            },
            default = true,
          },
          {
            id = "terrain_detail",
            kind = "toggle",
            label = { en = "Terrain Micro-Detail", ru = "Детализация ландшафта" },
            desc = {
              en = "Adds crisp procedural surface detail to close-up ground textures.",
              ru = "Добавляет чёткую процедурную фактуру поверхности земли на близкой дистанции.",
            },
            default = true,
          },
          {
            id = "grass_quality",
            kind = "selector",
            label = { en = "3D Grass", ru = "3D-трава" },
            desc = {
              en = "Procedural 3D post-apocalyptic grass with wind, shadows, and vehicle/infantry bending.",
              ru = "Процедурная 3D-трава с ветром, тенями и приминанием техникой и пехотой.",
            },
            default = "3",
            options = {
              { value = "0", label = { en = "Off (Original)", ru = "Выкл (оригинал)" } },
              { value = "1", label = { en = "Low",            ru = "Низко" } },
              { value = "2", label = { en = "Medium",         ru = "Средне" } },
              { value = "3", label = { en = "High",           ru = "Высоко" } },
            },
          },
          {
            id = "adaptive_fog",
            kind = "toggle",
            label = { en = "Adaptive Camera Fog", ru = "Адаптивный туман" },
            desc = {
              en = "Pushes distance fog back when zoomed high so the battlefield stays readable.",
              ru = "Отодвигает дальний туман при высоком подъёме камеры, сохраняя читаемость карты.",
            },
            default = true,
          },
          {
            id = "object_lod",
            kind = "toggle",
            label = { en = "Object LOD", ru = "LOD объектов" },
            desc = {
              en = "Simplifies distant units, buildings, and trees into lower-detail models. Off keeps maximum detail.",
              ru = "Упрощает модели техники, бойцов, зданий и деревьев на расстоянии. Выкл: всегда максимальная детализация.",
            },
            default = false,
          },
          {
            id = "terrain_lod",
            kind = "toggle",
            label = { en = "Terrain LOD", ru = "LOD ландшафта" },
            desc = {
              en = "Simplifies distant terrain geometry into coarser polygons. Off keeps maximum terrain detail.",
              ru = "Упрощает сетку рельефа на расстоянии. Выкл: всегда максимальная детализация ландшафта.",
            },
            default = false,
          },
        },
      },
      {
        id = "gameplay",
        label = { en = "Gameplay", ru = "Геймплей" },
        rows = {
          {
            id = "control_preset",
            kind = "selector",
            label = { en = "Control Preset", ru = "Схема управления" },
            desc = {
              en = "Modern moves camera pan to WASD, rotation to Q/E, and pause to Space; Classic keeps 2002 defaults.",
              ru = "Современная переносит камеру на WASD, поворот на Q/E и паузу на Пробел; Классическая сохраняет раскладку 2002 года.",
            },
            default = "modern",
            options = {
              { value = "modern",  label = { en = "Modern (WASD + QE)", ru = "Современное (WASD + QE)" } },
              { value = "classic", label = { en = "Classic (2002)",     ru = "Классическое (2002)" } },
            },
          },
          {
            id = "active_pause",
            kind = "toggle",
            label = { en = "Tactical Active Pause", ru = "Тактическая активная пауза" },
            desc = {
              en = "Lets you move the camera and issue orders while paused in single-player.",
              ru = "Позволяет свободно двигать камеру и отдавать приказы во время паузы в одиночной игре.",
            },
            default = true,
          },
          {
            id = "active_pause_show_routes",
            kind = "toggle",
            label = { en = "Pause Route Lines", ru = "Маршруты на паузе" },
            desc = {
              en = "Draw planned path lines in addition to destination markers during active pause.",
              ru = "Отображать линии маршрутов вместе с точками назначения во время активной паузы.",
            },
            default = false,
          },
          {
            id = "pathfinding",
            kind = "toggle",
            label = { en = "Improved Pathfinding", ru = "Улучшенный поиск пути" },
            desc = {
              en = "Faster Smart A* routing and deadlock breaking for squads and vehicles (SP only).",
              ru = "Быстрый поиск пути Smart A* и разводка пробок для пехоты и техники (только одиночная игра).",
            },
            default = true,
          },
          {
            id = "loot_highlight",
            kind = "toggle",
            label = { en = "Loot Highlight (Alt)", ru = "Подсветка лута (Alt)" },
            desc = {
              en = "Hold Alt in missions to highlight visible crates and dropped items on the ground.",
              ru = "Удерживайте Alt в миссии для подсветки видимых ящиков и предметов на земле.",
            },
            default = true,
          },
          {
            id = "camera_limits",
            kind = "toggle",
            label = { en = "Expanded Tactical Camera", ru = "Расширенная камера" },
            desc = {
              en = "Allows zooming higher over the battlefield with Shift fast panning.",
              ru = "Увеличивает максимальную высоту обзора поля боя и добавляет ускорение камеры по Shift.",
            },
            default = true,
          },
          {
            id = "video_mode",
            kind = "selector",
            label = { en = "Videos", ru = "Видеоролики" },
            desc = {
              en = "Fullscreen intro and cutscene playback: centered 1:1, scaled 4:3, or skip startup intros.",
              ru = "Режим полноэкранных роликов: по центру 1:1, растянуть с сохранением 4:3 или не показывать заставки.",
            },
            default = "fit",
            options = {
              { value = "center", label = { en = "Center",      ru = "Центрировать" } },
              { value = "fit",    label = { en = "Scale (4:3)", ru = "Растянуть" } },
              { value = "skip",   label = { en = "Off",         ru = "Не показывать" } },
            },
          },
        },
      },
    },
  },

  needs_setup = function()
    return not check_fast_validation()
  end,

  setup = function()
    run_setup_wizard()
  end,

  load_settings = function(defaults)
    return load_settings_from_ini(defaults)
  end,

  save_settings = function(values)
    write_settings_to_ini(values)
  end,

  reset_settings = function(defaults)
    write_settings_to_ini(defaults, true)
    return defaults
  end,

  launch = function(_mode_id, settings)
    if not bw.fs.is_file(ini_path) then
      write_settings_to_ini(settings)
    end
    local args = {}
    local extra = bw.env.passthrough_args()
    if type(extra) == "table" then
      for i = 1, #extra do
        args[#args + 1] = extra[i]
      end
    end
    return {
      exe = bw.fs.join(exe_dir, "soa.exe"),
      args = args,
      cwd = exe_dir,
      wait = true,
    }
  end,
}
