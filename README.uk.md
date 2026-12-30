# NeuralNote-Logic — Audio-to-MIDI для Logic Pro (Apple Silicon + Metal GPU + ARA2)

Локальний Audio-to-MIDI плагін (**AU / VST3 / Standalone**) на базі open-source [NeuralNote v2](https://github.com/DamRsn/NeuralNote) (Apache-2.0) та рушіїв `muscriptor.cpp` / `dettato.cpp` (моделі MuScriptor Small / Medium / Large і Dettato), спеціально адаптований для **нативного Logic Pro на Apple Silicon (M1–M4) без Rosetta**.

## Чому тут поєднані `Shift + W` Bridge та ARA2

- **Apple Silicon Logic Pro не підтримує ARA2 у нативному режимі** — лише під Rosetta (`x86_64`), де вимикається прискорення **Apple Metal GPU**.
- Тому **NeuralNote-Logic** дає обидва варіанти:
  1. **`Shift + W` Logic Bridge (рекомендовано, нативний Apple Silicon + Metal GPU):** легкий фоновий додаток `NeuralNote Logic Bridge.app` (`LSUIElement`), який миттєво (<100 мс) передає виділений аудіорегіон із Logic Pro прямо у відкритий AU-плагін (без очікування програвання, без зміни файлу і без втрати фокусу Logic).
  2. **Повноцінна підтримка ARA2 (`Celemony ARA_SDK v2.3.0`):** працює в ARA2-сумісних DAW (REAPER, Cubase, Studio One, а також Logic Pro під Rosetta/Intel — або нативно, щойно Apple додасть підтримку).

## Нові можливості для Logic Pro та workflow у стилі `ai-transcriber`

- **Миттєвий імпорт регіону через `Shift + W`** (`NeuralNote Logic Bridge.app` + атомарна IPC-черга з Darwin notifications).
- **Підтримка `.caf` (Core Audio Format / Apple Loops)** на macOS.
- **Автосинхронізація BPM та розміру такту** з проєктом Logic Pro (навіть коли транспорт зупинено); клік по підпису `EXPORT TEMPO` повертає живий темп проєкту.
- **Обрізка аудіо в памʼяті (`Shift + Drag` → `Crop`):** зручно, коли `Shift + W` передає довгий вихідний запис для короткого нарізаного регіону. Оригінальний файл на диску **ніколи не змінюється**.
- **Окреме перетягування MIDI для кожного інструмента** (іконка завантаження біля кнопок `M` / `S` у боковій панелі) прямо на Software Instrument треки в Logic Pro.
- **Експорт лише активних (незамʼючених / соло) інструментів** та опція **зведення мелодійних партій на MIDI Channel 1** (ударні лишаються на каналі 10).
- **Безпечний офлайн-захват** (`isNonRealtime()` retry) для Selection-Based Processing та офлайн-баунсу.

---

## Збірка та встановлення на Mac (1 команда)

### Вимоги
- macOS 11+ (Apple Silicon M1/M2/M3/M4 рекомендовано; підтримується і Intel `x86_64`).
- Xcode або Command Line Tools (`xcode-select --install`).
- `cmake` (`>= 3.24`), `python3`, `git` (опційно `ninja` через `brew install ninja cmake`).
- *(Бажано)* Metal Toolchain для прекомпіляції шейдерів під час збірки:
  ```bash
  xcodebuild -downloadComponent MetalToolchain
  ```
  Якщо не встановлено — скрипт автоматично збере з `-DGGS_METAL_PRECOMPILED=OFF`.

### Запуск збірки

```bash
chmod +x scripts/build_macos.sh
./scripts/build_macos.sh --install
```

Скрипт автоматично:
1. Ініціалізує всі сабмодулі (включно з `ThirdParty/ARA_SDK`).
2. Збере `NeuralNote.component` (AU + ARA2), `NeuralNote.vst3` (VST3 + ARA2), `NeuralNote.app` та `NeuralNote Logic Bridge.app`.
3. Скопіює їх у `~/Library/Audio/Plug-Ins/Components/`, `~/Library/Audio/Plug-Ins/VST3/` та `~/Applications/`.
4. Виконає ad-hoc підпис (`codesign --force --deep --sign -`) і перевірку через `auval -v aufx NRNT DrAu`.

---

## Одноразове налаштування `Shift + W` у Logic Pro (15 секунд)

1. Відкрийте **Logic Pro → Settings → Audio → File Editor**.
2. Натисніть на шлях біля **External Sample Editor**.
3. Виберіть **`~/Applications/NeuralNote Logic Bridge.app`**.

Готово! Якщо ви забудете шлях, відкрийте меню шестерні в плагіні → **Logic Pro & MIDI Export → How to set up Shift+W in Logic Pro...** (кнопка також покаже `NeuralNote Logic Bridge.app` у Finder).

---

## Як користуватися в проєкті Logic Pro

1. Вставте **NeuralNote** як **Audio FX** на будь-яку доріжку в проєкті (наприклад, на ту саму аудіодоріжку або на окрему Aux/Master-шину).
2. При першому запуску натисніть кнопку моделі вгорі й завантажте потрібну модель (рекомендовано **MuScriptor Small** або **Medium** для Apple Silicon).
3. Виділіть потрібний аудіорегіон на таймлайні Logic Pro й натисніть **`Shift + W`**.
   - Якщо відкрите вікно AU-плагіна, аудіо миттєво потрапить у нього (і авторозпізнавання запуститься автоматично, якщо не вимкнено в налаштуваннях).
   - Якщо жодне вікно плагіна не відкрите, автоматично запуститься Standalone `NeuralNote.app`.
4. *(За потреби)* Якщо `Shift + W` відкрив повний файл, а потрібен лише фрагмент — виділіть ділянку на хвильовій формі за допомогою **`Shift + Drag`** (або правою кнопкою миші) і натисніть **`Crop`** у верхній панелі.
5. Коли ноти зʼявляться:
   - Натисніть **Drag MIDI out**, щоб перетягнути всі активні інструменти на таймлайн Logic Pro (Logic автоматично розкладе їх по окремих доріжках із назвами та під BPM проєкту), **або**
   - Перетягніть іконку завантаження (`⤓`) на рядку конкретного інструмента в лівій панелі прямо на потрібний Software Instrument трек.

### Налаштування (`⚙ → Logic Pro & MIDI Export`)
- **Logic Bridge: Receive Shift+W** — увімкнути/вимкнути прийом гарячої клавіші в цьому інстансі.
- **Auto-transcribe on Shift+W / ARA import** — автоматично запускати транскрибацію одразу після отримання аудіо.
- **Export unmuted/soloed instruments only** — експортувати лише активні (не замʼючені / соло) інструменти.
- **Merge melodic MIDI to Channel 1** — звести всі мелодійні партії на MIDI-канал 1 (ударні лишаються на каналі 10).

### Робота через ARA2
- Вставте плагін як ARA-ефект у DAW з нативним ARA2 (або у Logic Pro, запущеному через Rosetta).
- Виділіть один або кілька фрагментів на доріжці — плагін підтягне їх із збереженням пауз між фрагментами, темпу й тактового зміщення (`ARA Sync` дозволяє повторно синхронізувати виділені регіони будь-коли).

---

## Ліцензії
- Код **NeuralNote** та доповнень **NeuralNote-Logic**: **Apache-2.0**.
- `Celemony ARA_SDK`: **Apache-2.0**.
- Ваги моделей **MuScriptor** завантажуються окремо та мають ліцензію **CC BY-NC 4.0** (некомерційне використання).
