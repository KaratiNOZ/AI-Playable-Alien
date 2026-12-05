# Alien Playable

<p align="center">
  <a href="https://github.com/KaratiNOZ/AI-Playable-Alien">
    <img src="https://img.shields.io/badge/GitHub-Repository-181717?style=for-the-badge&logo=github" alt="GitHub">
  </a>
  <a href="https://www.nexusmods.com/alienisolation/mods/181">
    <img src="https://img.shields.io/badge/Nexus_Mods-Download-orange?style=for-the-badge&logo=nexusmods" alt="Nexus Mods">
  </a>
  <a href="https://discord.gg/tNUWtQ6m9m">
    <img src="https://img.shields.io/badge/Discord-Community-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Discord">
  </a>
  <a href="https://www.youtube.com/@pirlet8014">
    <img src="https://img.shields.io/badge/YouTube-Videos-FF0000?style=for-the-badge&logo=youtube&logoColor=white" alt="YouTube">
  </a>
</p>

<p align="center">
  <a href="#english">English</a> | <a href="#русский">Русский</a>
</p>

---

<a name="english"></a>
## 🇬🇧 English

<p align="center">
  <b>Play as the Alien, Facehugger, and Android in Alien: Isolation.</b>
</p>

Gagen's Playable Alien is a mod that lets you take control of different creatures and characters from Alien: Isolation, using their native animations, movement and abilities.

> **Beta Notice:** The mod is still under development. Bugs and occasional crashes may occur. Please report issues in the repository.

**Requirements**
- Windows 10 / 11
- Steam version recommended (`AI.exe` from `17.02.2015`)
- No additional software required

### Update — 30 November 2026

**0.23-beta**

- **Ceiling vent ambush.** Press M while in the overhead ducts to set up an ambush, then press M again to leave it.
- **Suspicious items.** Hold F to inspect a flare or noisemaker. The result shows an approximate throw direction and distance relative to the current camera view.
- **Suspicious places.** Hold F to inspect tall and low lockers, or look under supported tables, beds and examination couches. The furniture inspection data is supplied with the installer.
- **Replays.** Record and save a scene, then switch between Amanda, the Alien and a free camera during playback. Set the recording length in minutes and seconds and choose a save folder.
- **Photo mode.** Lock the camera, adjust camera smoothing, select the Alien’s animation and frame, and place lights and moving haze in 3D.
- **Menus and installer.** Resize the in-game menu, reorder and hide sections, and save your theme. The installer has six languages and a diagnostics page with log locations.

**Known issues:** Blood decals from an attack can remain visible before the hit during replay. The Alien model can jitter during T turns. Duct visibility and lighting remain experimental.

### 🚀 Quick Start

1. Unpack the archive **anywhere except `Program Files`**.
2. Close the game.
3. Run `AlienModSetup.exe`, open **Installation**, check the game folder and select **Install**. Keep `AlienModSetupWorker.exe` beside the installer.
4. Click **Play with mod**.
5. Press **Delete** or **Insert** in-game to open the mod menu.

> **Restore original files** rolls back the installed game files. **Verify files** checks the selected components. In **Diagnostics**, you can copy the full report and find the installer, game, and crash logs.

### ⌨️ Controls

| Key | Action |
| :--- | :--- |
| **B** | Play as the Alien / Return to Amanda |
| **WASD** | Movement |
| **LMB / RMB** | Attack / Select target |
| **E** | Vent interactions |
| **Q** | Emerge near Amanda |
| **V** | Switch camera view |
| **Z (hold)** | Turn towards camera crosshair |
| **G** | Alien voice |
| **H** | Switch to Facehugger / Android |
| **F5 / F6** | Quick save / load as Amanda in single-player (Steam, same level) |
| **Shift+F6** | Toggle floor crawling (F6 on builds without quick saves) |
| **F (hold)** | Inspect an item or hiding place |
| **M** | Enter or leave a ceiling vent ambush |
| **F9** | Photo mode |
| **Delete / Insert** | Open / Close mod menu |

### 🦠 Other Features

- **Facehugger:** Select nearby targets and leap to attack.
- **Android:** Play as a Working Joe, move and attack.
- **AI Modes:** Configure behaviors of other Facehuggers and androids.
- **Photo Mode:** Free camera, time control and post-processing, plus adjustable poses, lights and haze.
- **Game builds:** The mod resolves addresses by signature at startup. Steam is recommended. GOG and Epic support is experimental, and feature availability depends on the signatures found in each build.

### 🛠 For developers

Building another mod for Alien: Isolation (e.g. multiplayer)? `AlienModUI.dll` exports a stable C ABI:
version info, live state snapshots, an event ring, network-play override and a full takeover switch for
the built-in multiplayer. See **[API.md](API.md)** (EN/RU) and the shipped `alienmod_api.h`.

---

<a name="русский"></a>
## 🇷🇺 Русский

<p align="center">
  <b>Играйте за Чужого, Лицехвата и Андроида в Alien: Isolation.</b>
</p>

Gagen's Playable Alien — мод, позволяющий управлять разными существами и персонажами из Alien: Isolation, используя их оригинальные анимации, передвижение и способности.

> **Бета:** Мод находится в разработке. Возможны баги и вылеты. Пожалуйста, сообщайте о проблемах в репозитории.

**Требования**
- Windows 10 / 11
- Рекомендуется Steam-версия (`AI.exe` от `17.02.2015`)
- Дополнительное ПО не требуется

### Обновление — 30 ноября 2026

**0.23-beta**

- **Засада в потолочной вентиляции.** В шахте нажмите M, чтобы занять засаду. Повторное нажатие выводит из засады.
- **Подозрительные предметы.** Удерживайте F для осмотра фаера или шумелки. Подсказка показывает примерное направление и расстояние до места броска с учётом текущего ракурса камеры.
- **Осмотр укрытий.** Удерживайте F, чтобы проверить высокий или низкий шкафчик либо заглянуть под поддерживаемый стол, койку или кушетку. Данные для осмотра мебели идут вместе с установщиком.
- **Повторы.** Записывайте и сохраняйте сцены, переключайте виды Аманды, Чужого и свободную камеру во время просмотра. Длительность записи задаётся в минутах и секундах, папку сохранения можно выбрать.
- **Фоторежим.** Можно зафиксировать ракурс, настроить плавность, выбрать анимацию и кадр Чужого, расставить свет и движущуюся дымку в 3D.
- **Меню и установщик.** Размер игрового меню, порядок и видимость разделов и тема настраиваются. В установщике шесть языков и раздел диагностики с путями к логам.

**Известные проблемы:** В повторе декали крови могут оставаться видимыми до удара. Модель Чужого может дрожать при разворотах T. Видимость и освещение в шахтах остаются экспериментальными.

### 🚀 Быстрый старт

1. Распакуйте архив **куда угодно, кроме `Program Files`**.
2. Закройте игру.
3. Запустите `AlienModSetup.exe`, откройте **«Установка»**, проверьте папку игры и нажмите **«Установить»**. Оставьте `AlienModSetupWorker.exe` рядом с установщиком.
4. Нажмите **«Играть с модом»**.
5. В игре нажмите **Delete** или **Insert**, чтобы открыть меню мода.

> **«Вернуть оригиналы»** восстанавливает изменённые файлы игры. **«Проверить файлы»** проверяет выбранные компоненты. В разделе **«Диагностика»** можно скопировать полный отчёт и найти логи установщика, игры и вылетов.

### ⌨️ Управление

| Клавиша | Действие |
| :--- | :--- |
| **B** | Играть за Чужого / вернуться к Аманде |
| **WASD** | Движение |
| **ЛКМ / ПКМ** | Атака / выбор цели |
| **E** | Взаимодействие с вентиляцией |
| **Q** | Вылезти рядом с Амандой |
| **V** | Переключение вида камеры |
| **Z (удерживать)** | Поворот в сторону прицела камеры |
| **G** | Голос Чужого |
| **H** | Переключение на Лицехвата / Андроида |
| **F5 / F6** | Быстрое сохранение / загрузка за Аманду (Steam, одиночная игра, тот же уровень) |
| **Shift+F6** | Включить или выключить ползание по полу (F6 в сборках без быстрых сохранений) |
| **F (удерживать)** | Осмотр предмета или укрытия |
| **M** | Занять или покинуть засаду в потолочной шахте |
| **F9** | Фоторежим |
| **Delete / Insert** | Открыть / закрыть меню мода |

### 🦠 Другие возможности

- **Лицехват:** Выбор ближайших целей и прыжок для атаки.
- **Андроид:** Управление Рабочим Джо, передвижение и атаки.
- **Режимы ИИ:** Настройка поведения других лицехватов и андроидов.
- **Фоторежим:** Свободная камера, управление временем и постобработка, настраиваемые позы, свет и дымка.
- **Версии игры:** Мод находит адреса по сигнатурам при запуске. Рекомендуется Steam. Поддержка GOG и Epic экспериментальная, доступность функций зависит от сигнатур конкретной сборки.

### 🛠 Для разработчиков

Делаете другой мод для Alien: Isolation (например, мультиплеер)? `AlienModUI.dll` экспортирует стабильный
C ABI: версия, снапшоты состояния, кольцо событий, флаг сетевой игры и полное отключение встроенного
мультиплеера. Смотрите **[API.md](API.md)** (EN/RU) и `alienmod_api.h` в архиве релиза.
