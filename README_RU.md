# moonlight для CoreELEC 22 (Ugoos AM9 Pro, S905X5, aarch64) — сборка через GitHub Actions

## Что и почему
- **V4L2-декодер здесь невозможен**: в ядре 5.15 Amlogic нет stateful-декодер-нод (есть только amlvideo/v4lvideo/vdin).
  Kodi на этой же прошивке декодирует через legacy **amcodec** (`/dev/amstream`, libamcodec) — по этому пути и идём.
- Причина падения Luna: `IonVideo frame receiver allocation failed` / `unsupport format 10` / `codec_init error`.
  В оригинальном `aml.c` поля `dec_mode` и `video_path` стоят под `#ifdef STREAM_TYPE_FRAME`, но это enum, не макрос →
  поля остаются 0 (старый режим). Kodi CE22 ставит `STREAM_TYPE_FRAME` + `FRAME_BASE_PATH_AMLVIDEO_AMVIDEO`.
  Наш `patches/aml.c` делает так же, плюс: H.264 4K идёт как обычный VFORMAT_H264 (а не 4K2K), tsync выключается,
  `/dev/video10` не обязателен, подробный лог `[aml] ...`.

## Как запустить
1. Создайте на GitHub пустой репозиторий, залейте содержимое этой папки (с `.github/`).
2. Вкладка **Actions → moonlight for CoreELEC 22 → Run workflow**.
3. Скачайте артефакт `moonlight64-ce22` → внутри `moonlight64-ce22.zip`.
4. Распакуйте так, чтобы получилось `/storage/.kodi/userdata/addon_data/service.phoneremote/moonlight64/bin/moonlight` и `.../moonlight64/lib/*.so`.
   `chmod +x .../moonlight64/bin/moonlight`.
5. Phone Remote → Статус → Дистанционная игра: сам найдёт эту сборку (путь уже в списке поиска).

Если шаг «libamcodec» упал (403 на sources.coreelec.org): положите заголовки amcodec и `libamcodec.so` с приставки в `deps/amcodec/` (см. README там).

## Итерации без пересборки (переменные окружения для moonlight)
`ML_AML_DECMODE=frame|stream|single`, `ML_AML_PARAM=1|2|3`, `ML_AML_PAUSE=1`, `ML_AML_THREAD=0|1`, `ML_AML_4K2K=1`, `ML_AML_PATH=N`.
Например: `ML_AML_DECMODE=stream /storage/.../moonlight stream ...`.

## Что прислать, если не заработает
- вывод шага «поля codec_para_t» из лога Actions;
- `luna_moonlight.log` (строки `[aml] ...`) и `dmesg | tail -80` сразу после попытки;
- `ls -l /dev/amstream* /dev/video*; cat /sys/class/vfm/map`.

Честно: сборка не проверялась на приставке (у меня нет aarch64/устройства), вероятны 1–3 итерации.
