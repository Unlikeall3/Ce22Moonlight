# moonlight для CoreELEC 22 (Amlogic, aarch64)

Собирает moonlight-embedded с плагином `libmoonlight-aml.so`, который запускает аппаратный декодер
в frame-режиме (как Kodi), перебирая несколько вариантов video_path до рабочего.

## Как собрать (GitHub Actions)
1. Создайте пустой репозиторий на GitHub и загрузите в него все файлы этой папки (включая `.github/workflows/build.yml`).
2. Вкладка **Actions → build-moonlight-ce22 → Run workflow**.
3. После завершения скачайте артефакт `moonlight64-ce22` (внутри `moonlight64-ce22.zip`).
4. Распакуйте на приставке в `/storage/.kodi/userdata/addon_data/service.phoneremote/` так, чтобы получилось
   `.../moonlight64/bin/moonlight` и `.../moonlight64/lib/libmoonlight-aml.so`. Либо загрузите zip в Phone Remote.

## Как собрать (Docker на ПК)
`docker run --rm --platform linux/arm64 -v "$PWD":/src -w /src ubuntu:24.04 bash build.sh`
(результат: `_work/moonlight64-ce22.zip`; нужен qemu/binfmt, сборка идёт 10–20 минут).

## Если не запустится
В журнале moonlight будут строки `AML: вариант N/M: …` — какой вариант пробовался и какой сработал.
Принудительно выбрать вариант: переменная `MOONLIGHT_AML_ATTEMPT=N`. Пришлите журнал и вывод шага «варианты видеопути в codec.h» из логов сборки.
