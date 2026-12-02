<div align="center">

**🇷🇺 Русский** · [**🇬🇧 English**](README_EN.md)

# Majestic Upscaler

### ReShade 6 аддон: NVIDIA DLSS · AMD FSR 3.1 · TAA для GTA V Legacy & Majestic RP

[![CI Build](https://img.shields.io/github/actions/workflow/status/dxrk666/Majestic-Upscaler/build.yml?branch=main&style=for-the-badge&label=CI%20Build)](https://github.com/dxrk666/Majestic-Upscaler/actions/workflows/build.yml)
[![Version](https://img.shields.io/badge/release-v2.1.0-E81C5A?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler/releases/latest)
[![Platform](https://img.shields.io/badge/GTA%20V%20Legacy-D3D11%20x64-1D2230?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler)
[![ReShade](https://img.shields.io/badge/ReShade-6.7.3%2B%20(Full%20Add--on)-1ACE86?style=for-the-badge)](https://reshade.me/)
[![License](https://img.shields.io/badge/license-MIT-96A1B6?style=for-the-badge)](LICENSE)

[**Скачать релиз (Releases)**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest) · [**YouTube Демо**](https://youtu.be/5dgGDXqpjSA) · [**Гайд установки (Majestic RP)**](docs/INSTALL_MAJESTIC_RU.md) · [**Безопасность**](SECURITY.md) · [**Лицензии 3rd-party**](THIRD_PARTY_NOTICES.md) · [**Архитектура**](docs/ARCHITECTURE.md) · [**Changelog**](docs/CHANGELOG.md)

</div>

---

**Majestic Upscaler** добавляет в **GTA V Legacy (DirectX 11)** полноценное временное сглаживание и апскейлинг — **NVIDIA DLSS (DLAA / Upscaling)**, **AMD FSR 3.1** и встроенный **TAA** — без мыла, без шлейфов за машинами на **350–440+ км/ч**, с сохранением **1:1 яркости LED-дисков и неона** ночью, с автоотключением защиты LED днём *(0% вибрации текстур)*, с поддержкой **растянутых форматов `5:4` / `4:3` / `21:9`**, **`Post FX: Стандарт`** и полной совместимостью с **Majestic RP** (CEF / Web UI) и графическими модами (**Vanilla, Redux, NVE, QuantV**).

---

## Демонстрация (YouTube)

<div align="center">

[![Majestic Upscaler — YouTube Демо](https://img.youtube.com/vi/5dgGDXqpjSA/maxresdefault.jpg)](https://youtu.be/5dgGDXqpjSA)

*Нажмите на превью, чтобы открыть официальный 1080p60 шоукейс на YouTube: [youtu.be/5dgGDXqpjSA](https://youtu.be/5dgGDXqpjSA)*

</div>

---

## Сравнение «До / После» (реальные дампы RTX 4050)

### 1. Native `1920×1200` DLAA (`Frame Scaling 1.000`) — город, кузов и LED-диски
![Native 1920x1200 DLAA — До / После на реальном дампе RTX 4050](docs/assets/showcase_dlaa_native.png)

### 2. Апскейлинг `0.833×` (`1600×1000 → 1920×1200`) — прирост FPS + чёткость выше натива
![DLSS Upscaling 0.833x — До / После на реальных дампах RTX 4050](docs/assets/showcase_dlss_upscaling.png)

### 3. Высокая скорость на трассе — `3D Motion Vectors` + `DLAA Preset K`
![Трасса на высокой скорости — До / После DLAA и 3D Motion Vectors](docs/assets/showcase_highway_speed.png)

### 4. Глубокая ночь (`23:00`) — `0%` ночных шлейфов на 340+ км/ч и `1:1` яркость LED-дисков
![Ночное сравнение 23:00 — Majestic Upscaler v2.0.4](docs/assets/night_comparison.png)

> *Все скриншоты получены напрямую из реальных HDR-дампов GTA V Legacy на RTX 4050 без ретуши: кропы выполнены в режиме `1:1 Nearest-Neighbor`, чтобы «лесенки» исходного кадра и чистота сглаживания DLSS были видны абсолютно честно.*

---

## Возможности

| Бэкенд | Видеокарты | Внешние DLL | Режимы | Особенности |
|---|---|---|---|---|
| **NVIDIA DLSS** | NVIDIA RTX (20 / 30 / 40 / 50) | `DLSS\nvngx_dlss.dll` | DLAA (`1:1`) и Upscaling (`< 1.0`) | Пресеты `Default / E (CNN) / J / K / L / M`, **AdaptiveExp**, **Night-Only HDR LED Guard**, HDR RCAS |
| **AMD FSR 3.1** | NVIDIA (GTX/RTX), AMD, Intel | `FSR\amd_fidelityfx_dx12.dll` *(системный DX12)* | Native AA (`1:1`) и Upscaling (`< 1.0`) | Встроенный D3D11→D3D12 interop sidecar, **Reactive Mask**, встроенный RCAS |
| **Встроенный TAA** | Любые D3D11 GPU | **Не требуются** | Native AA (`1:1`) | HDR-safe Catmull-Rom, Karis YCoCg variance clipping, геометрическая деокклюзия глубины, Anti-Flicker |

### Ключевые инженерные решения `v2.1.0`
- **3D Motion Vectors с Rigid-Body консенсусом (до 32 объектов одновременно)** — кластерное пообъектное отслеживание до **32** движущихся авто, мотоциклов, колёс и пешеходов на скоростях **440+ км/ч** и при просадках фреймтайма без перекрёстных артефактов сабмешей.
- **Умная адаптивная экспозиция (`AdaptiveExp`) + `Night-Only HDR LED Guard`** — днём, в пасмурную погоду и на закате (`t1.a >= 0.035`) `HDR LED Guard` автоматически отключается (**0.000% изменённых пикселей**, нулевая вибрация текстур), а в глубокой ночи плавно восстанавливает `1:1` яркость стоячих и крутящихся LED-спиц при `0.00%` шлейфов на `340+ км/ч`.
- **Полная поддержка `5:4` / `4:3` / `3:2` / `21:9`, `Post FX / Шейдеры: Стандарт` и автопоиск `postfx.fxc`** — корректный захват камеры при любых растянутых соотношениях сторон и автоматический HDR→LDR автопоиск Post-FX / Composite шейдеров (с автопаузой джиттера и логированием CRC32 в `ReShade.log` при несовместимом графпаке или ENB).
- **Pre-Alpha Glass Depth & Reactive Mask** — захват глубины до прозрачных стёкол + реактивная маска для дождя, фар, неона и мокрого асфальта.
- **Настоящий апскейлинг через Frame Scaling `< 1.0`** — перенаправление composite RTV до нативного разрешения монитора с автокоррекцией Texture LOD Bias (живой сдвиг без перезапуска игры).
- **Web UI / Overlay Device Gate** — строгая привязка к окну `grcWindow` и D3D11 FL 11_0+: полностью игнорирует CEF/браузер Majestic RP, NUI и сторонние оверлеи.
- **Majestic Studio UI (RU / EN)** — компактное меню прямо в оверлее ReShade (`Home`), 4 быстрых профиля (`Кино`, `Баланс`, `Ночь`, `Макс FPS`), мониторинг FPS / GPU ms / VRAM, 6 debug-режимов, горячая клавиша `F9`.

---

## Быстрая установка на Majestic RP

> Подробная пошаговая инструкция с разбором всех настроек и решением проблем: [**docs/INSTALL_MAJESTIC_RU.md**](docs/INSTALL_MAJESTIC_RU.md)

### Шаг 1 — Включите ReShade в Majestic Launcher
Установите **ReShade** прямо внутри **Majestic Launcher** *(встроенная установка графики в лаунчере)* — скачивать его вручную не обязательно.
*(Если ставите ReShade отдельно с [reshade.me](https://reshade.me/) — выбирайте версию **6.7.3+ with full add-on support**, обычная сборка без add-on support блокирует `.addon64`.)*

### Шаг 2 — Скачайте архив из Releases
Откройте [**Releases → v2.1.0**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest) — доступны варианты на выбор:
- **`Majestic_Upscaler_v2.1.0_Full_Pack.zip`** — полный готовый пакет (`Majestic_Upscaler.addon64` + `DLSS` + `FSR 3.1`) для быстрой установки;
- **`Majestic_Upscaler_v2.1.0_Clean_NoProprietaryDLLs.zip`** — чистый архив **без проприетарных DLL** (только MIT-аддон `Majestic_Upscaler.addon64` + документация; подходит для модерации лаунчера, работы со встроенным TAA или самостоятельного добавления официальных DLL от NVIDIA/AMD);
- **`Majestic_Upscaler.addon64`** + **`SHA256SUMS.txt`** — отдельный бинарник и контрольные суммы SHA-256 для проверки целостности.

Проверка контрольной суммы в PowerShell:
```powershell
Get-FileHash .\Majestic_Upscaler.addon64 -Algorithm SHA256
```

### Шаг 3 — Распакуйте в папку графики Majestic Launcher
Вставьте путь в `Win + R`:
```text
%AppData%\majestic-launcher\Multiplayer\mods\graphics\
```
Распакуйте архив прямо в эту папку (рядом с `dxgi.dll` ReShade):
```text
mods\graphics\
├── dxgi.dll                          (ReShade 6 из Majestic Launcher)
├── Majestic_Upscaler.addon64         (аддон v2.1.0)
├── DLSS\
│   └── nvngx_dlss.dll                (опционально, для NVIDIA RTX — DLSS / DLAA)
└── FSR\
    └── amd_fidelityfx_dx12.dll       (опционально, для любых GPU — AMD FSR 3.1, использует системный DirectX 12)
```

### Шаг 4 — Обязательные настройки в самой GTA V
Откройте **Настройки → Графика**:
- **FXAA**: `Выкл`
- **MSAA**: `Выкл` *(обязательно — при включённом MSAA апскейлер автоматически ставится на паузу)*
- **NVIDIA TXAA**: `Выкл`
- **Спецэффекты (Post FX)**: `Высоко` или выше *(рекомендуется для полного HDR-конвейера; при `Стандарт` в `v2.1.0` включается автопоиск композита)*
- **Качество шейдеров**: `Высоко` или выше *(рекомендуется)*
- **Анизотропная фильтрация**: `x16`

Откройте **Настройки → Дополнительные настройки изображения → Масштабирование разрешения (Frame Scaling)**:
- `Выкл (1.000)` → **DLAA / Native AA** (максимальная чёткость в родном разрешении).
- `5/6 (0.833)` → **Ultra Quality Upscaling** (+15–25% FPS, картинка на уровне натива).
- `3/4 (0.750)` или `2/3 (0.667)` → **Quality Upscaling** (+30–50% FPS — отлично для ноутбуков и 1440p/4K).

### Шаг 5 — Откройте меню в игре
Нажмите **`Home`** (открыть ReShade) → перейдите на вкладку **`Majestic Upscaler`**.

---

## Быстрые профили в меню

| Профиль | Режим DLSS | Резкость | LOD Bias | Для чего |
|---|---|---|---|---|
| **Кино** *(макс. кач.)* | `Preset K` (Transformer) | `0.15` | `0.00` | Максимальная стабильность линий, проводов, заборов и LED-дисков |
| **Баланс** *(чёткость)* | `Preset K` (Transformer) | `0.22` | `-0.25` | Повышенная чёткость текстур, отлично с `Frame Scaling 0.833 / 0.750` |
| **Ночь** *(дождь)* | `Preset K` (Transformer) | `0.10` | `0.00` | Усиленная защита от мерцания мокрого асфальта и ночных отражений |
| **Макс FPS** *(быстрый)* | `Preset E` (CNN) | `0.00` | `-0.35` | Минимальная нагрузка на GPU (~1.0 мс на RTX 4050 Laptop) |

---

## Совместимость и известные ограничения

| Компонент | Статус | Поведение и рекомендации |
|---|---|---|
| **Vanilla / Redux / NVE / QuantV** | Полная совместимость | Экспозиция (`VS t1`) и глубина считываются напрямую из D3D11-конвейера GTA V. Работает как с `Post FX: Высоко+`, так и с `Post FX: Стандарт`. |
| **Форматы `16:9`, `16:10`, `5:4`, `4:3`, `21:9`, `32:9`** | Полная совместимость | Начиная с `v2.0.4` поддерживаются в том числе растянутые форматы `5:4` и `4:3` на мониторах `16:9`. |
| **ENB Series (`d3d11.dll` / `d3dcompiler_46e.dll`)** | Ограниченная / зависит от порядка хуков | ENB подменяет `d3d11.dll` и часто переписывает пост-обработку/композит своими шейдерами, из-за чего хэши Post-FX/Composite могут не совпадать, либо ENB может конфликтовать с ReShade 6 Add-on API. Если используете ENB + ReShade, загружайте ReShade как `dxgi.dll` (цепочка ENB `EnableProxyLibrary=false`), либо отключайте `UseEffect` в ENB при проблемах с захватом сцены. |
| **RTSS (RivaTuner / MSI Afterburner)** | Совместимо *(с оговоркой)* | Работает нормально, если в RTSS включён `Stealth mode` или стандартный `Application detection level = Low/Medium`. При конфликте оверлея с ReShade 6 переведите GTA V в режим `Low` или добавьте задержку инъекции в RTSS. |
| **NVIDIA App / GeForce Experience Overlay** | Совместимо | Стандартный оверлей и ShadowPlay работают без проблем; **отключите** встроенные фильтры *NVIDIA Freestyle / Game Filter* (они дублируют постобработку ReShade и снижают FPS). |
| **Discord Overlay / Steam Overlay** | Совместимо | Изолированы через `device_gate` (`grcWindow` D3D11). Если при запуске с Discord Overlay пропадает курсор в меню `Home`, отключите аппаратное ускорение оверлея Discord для `GTA5.exe`. |
| **Другие `.addon64` в ReShade** | Зависит от типа аддона | **Никогда не загружайте одновременно два временных апскейлера** (например, `Majestic_Upscaler.addon64` вместе с другими DLSS/FSR/TAA-аддонами или `CoreFX` с активным апскейлом) — оба будут перехватывать один и тот же Post-FX/Composite проход и ломать буферы камеры/джиттера. Обычные ReShade `.fx`-шейдеры (цветокоррекция, LUT, резкость) и безобидные вспомогательные аддоны работают без проблем. |
| **MSAA / DirectX 10** | Не поддерживается | При включённом **MSAA** апскейлер автоматически встаёт на паузу (временное сглаживание требует не-MSAA depth/color). Требуется **DirectX 11** (`GTA V Legacy x64`; *GTA V Enhanced* на DX12 не поддерживается). |

---

## Безопасность и доверие

Полная спецификация безопасности доступна в [**SECURITY.md**](SECURITY.md), а разделение лицензий — в [**THIRD_PARTY_NOTICES.md**](THIRD_PARTY_NOTICES.md):
- Работает **исключительно через официальный ReShade 6 D3D11 Add-on API**.
- **Не читает и не патчит память** процесса GTA V, **не эмулирует ввод**, **не обращается к сети** (отсутствуют `ws2_32`, `winhttp`, `wininet`).
- Бинарник собран с полной PE-защитой (`ASLR`, `HEVA`, `DEP/NX`, `CFG`, `CET`, `/Brepro`, `/DEPENDENTLOADFLAG:0x800`, компактный статический TLS `< 128 Б` с ленивым выделением на куче), автоматической сборкой в **GitHub Actions** и проверкой хэшей через **`SHA256SUMS.txt`**.

---

## Сборка из исходников

### Требования
- **Windows 10 / 11 x64**
- **Visual Studio 2022 / 2026** (C++20, MSVC x64) + **Windows SDK** (`fxc.exe`)
- **CMake 3.20+**

Заголовки **ReShade API** (`external/reshade/include`) и **Dear ImGui** (`external/imgui`), а также скомпилированные байткоды шейдеров (`src/generated/`) уже включены в репозиторий — проект собирается полностью автономно:

```powershell
git clone https://github.com/dxrk666/Majestic-Upscaler.git
cd Majestic-Upscaler

# (Опционально) перекомпилировать все 9 HLSL-шейдеров:
scripts\build_shaders.bat

# Сборка публичного релиза + CPU unit-тестов (x64, /W4, CFG/CET/ASLR/DEP):
cmake -S . -B build -DMAJESTIC_DEV_CAPTURE=OFF -DMAJESTIC_BUILD_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure

# (Опционально, локально на ПК с GPU и Windows Graphics Tools) D3D11/D3D12 Debug Layer:
cmake -S . -B build -DMAJESTIC_BUILD_GPU_DIAG=ON
cmake --build build --config Release --target majestic_d3d_debug_layer
.\build\Release\majestic_d3d_debug_layer.exe --dll-dir .
```

Готовый файл появится по пути `build\Release\Majestic_Upscaler.addon64`.

---

## Дисклеймер

> **Дисклеймер:** **Majestic Upscaler** — независимый некоммерческий проект от сообщества. Аддон **не является официальным продуктом** и никак не аффилирован с **Majestic RP**, **Rockstar Games**, **Take-Two Interactive**, **alt:V**, **ReShade (crosire)**, **NVIDIA** или **AMD**. Все упомянутые названия, технологии (`DLSS`, `FSR`) и товарные знаки принадлежат их законным правообладателям.
> Проект работает исключительно на уровне визуального рендеринга через официальный **ReShade 6 Add-on API (DirectX 11)**, не модифицирует игровые файлы, не даёт игровых преимуществ и предоставляется «как есть» (**AS IS**) под лицензией MIT без каких-либо гарантий. Сторонние библиотеки (`NVIDIA DLSS` / `AMD FSR`) распространяются на условиях лицензий их правообладателей. Использование аддона на сторонних серверах осуществляется пользователем самостоятельно и на свой риск.

---

## Лицензия и благодарности

- Исходный код **Majestic Upscaler** распространяется под лицензией [**MIT**](LICENSE) — © 2026 **D666**.
- Условия сторонних заголовков (`ReShade API`, `Dear ImGui`) и опциональных библиотек (`NVIDIA DLSS`, `AMD FSR 3.1`) вынесены отдельно в [**THIRD_PARTY_NOTICES.md**](THIRD_PARTY_NOTICES.md).
