<div align="center">

# Majestic Upscaler

### Эталонный ReShade 6 аддон: NVIDIA DLSS · AMD FSR 3.1 · Reference TAA для GTA V Legacy & Majestic RP

[![Version](https://img.shields.io/badge/release-v2.0.3-E81C5A?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler/releases/latest)
[![Platform](https://img.shields.io/badge/GTA%20V%20Legacy-D3D11%20x64-1D2230?style=for-the-badge)](https://github.com/dxrk666/Majestic-Upscaler)
[![ReShade](https://img.shields.io/badge/ReShade-6.7.3%2B%20(Full%20Add--on)-1ACE86?style=for-the-badge)](https://reshade.me/)
[![License](https://img.shields.io/badge/license-MIT-96A1B6?style=for-the-badge)](LICENSE)

[**Скачать готовый пакет (Releases)**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest) · [**Подробный гайд установки на Majestic RP**](docs/INSTALL_MAJESTIC_RU.md) · [**Архитектура**](docs/ARCHITECTURE.md) · [**История изменений**](docs/CHANGELOG.md)

</div>

---

**Majestic Upscaler** добавляет в **GTA V Legacy (DirectX 11)** полноценное временное сглаживание и апскейлинг уровня современных AAA-игр — **NVIDIA DLSS (DLAA / Upscaling)**, **AMD FSR 3.1** и встроенный **Reference TAA** — без мыла, без шлейфов за машинами на **350–440+ км/ч**, с сохранением **1:1 яркости LED-дисков, фар и неона** даже в кромешной ночи, и с полной совместимостью с **Majestic RP** (CEF / Web UI) и графическими модами (**Vanilla, Redux, NVE, QuantV**).

![Majestic Upscaler v2.0.3 — сравнение ночью 23:00 на реальных дампах RTX 4050](docs/assets/night_comparison.png)

> *Реальные HDR-дампы GTA V Legacy (`23:00`, глубокая ночь, RTX 4050): **Majestic Upscaler v2.0.3** одновременно устраняет ночной шлейф за бампером на 340+ км/ч (`0.00%`) и сохраняет 1:1 яркость стоячих и крутящихся LED-дисков.*

---

## Возможности

| Бэкенд | Видеокарты | Внешние DLL | Режимы | Особенности |
|---|---|---|---|---|
| **NVIDIA DLSS** | NVIDIA RTX (20 / 30 / 40 / 50) | `DLSS\nvngx_dlss.dll` | DLAA (`1:1`) и Upscaling (`< 1.0`) | Пресеты `Default / E (CNN) / J / K / L / M`, **AdaptiveExp** + **HDR LED Guard**, HDR RCAS |
| **AMD FSR 3.1** | NVIDIA (GTX/RTX), AMD, Intel | `FSR\amd_fidelityfx_dx12.dll` + `D3D12Core.dll` | Native AA (`1:1`) и Upscaling (`< 1.0`) | Встроенный D3D11→D3D12 interop sidecar, **Reactive Mask**, встроенный RCAS |
| **Reference TAA** | Любые D3D11 GPU | **Не требуются** | Native AA (`1:1`) | HDR-safe Catmull-Rom, Karis YCoCg variance clipping, геометрическая деокклюзия глубины, Anti-Flicker |

### Ключевые инженерные решения `v2.0.3`
- **3D Motion Vectors с Rigid-Body консенсусом** — кластерное пообъектное отслеживание движущихся авто, мотоциклов, колёс и пешеходов на скоростях **440+ км/ч** и при просадках фреймтайма без перекрёстных артефактов сабмешей.
- **Умная адаптивная экспозиция (`AdaptiveExp`) + `HDR LED Guard`** — использует родную экспозицию GTA V днём и в сумерках, а в кромешной ночи автоматически поднимает внутреннюю экспозицию DLSS до ограниченного потолка `16×` + восстанавливает HDR-энергию тонких LED-спиц и света фар на асфальте (`0%` шлейфов, `1:1` яркость дисков).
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

### Шаг 2 — Скачайте готовый пакет
Откройте [**Releases → v2.0.3**](https://github.com/dxrk666/Majestic-Upscaler/releases/latest) и скачайте:
- **`Majestic_Upscaler_v2.0.3_Full_Pack.zip`** — полный готовый набор (`Majestic_Upscaler.addon64` + `DLSS` + `FSR 3.1`), **рекомендуется**;
- либо **`Majestic_Upscaler.addon64`** — только сам аддон, если DLL у вас уже установлены.

### Шаг 3 — Распакуйте в папку графики Majestic Launcher
По умолчанию папка находится здесь *(вставьте в проводник `Win + R`)*:
```text
%AppData%\majestic-launcher\Multiplayer\mods\graphics\
```
Распакуйте архив прямо в эту папку (рядом с `dxgi.dll` ReShade). Должна получиться структура:
```text
mods\graphics\
├── dxgi.dll                          (ваш ReShade 6 Full Add-on)
├── Majestic_Upscaler.addon64         (аддон v2.0.3)
├── DLSS\
│   └── nvngx_dlss.dll                (для NVIDIA RTX — DLSS / DLAA)
└── FSR\
    ├── amd_fidelityfx_dx12.dll       (для любых GPU — AMD FSR 3.1)
    └── D3D12\
        └── D3D12Core.dll             (DirectX 12 Agility SDK для FSR 3.1)
```

### Шаг 4 — Обязательные настройки в самой GTA V
Откройте **Настройки → Графика**:
- **FXAA**: `Выкл`
- **MSAA**: `Выкл` *(обязательно — при включённом MSAA апскейлер автоматически ставится на паузу)*
- **NVIDIA TXAA**: `Выкл`
- **Анизотропная фильтрация**: `x16`

Откройте **Настройки → Дополнительные настройки изображения → Масштабирование разрешения (Frame Scaling)**:
- `Выкл (1.000)` → **DLAA / Native AA** (максимальная чёткость в родном разрешении).
- `5/6 (0.833)` → **Ultra Quality Upscaling** (+15–25% FPS, картинка почти как натив).
- `3/4 (0.750)` или `2/3 (0.667)` → **Quality Upscaling** (+30–50% FPS — идеально для ноутбуков и 1440p/4K).

### Шаг 5 — Откройте меню в игре
Нажмите **`Home`** (открыть ReShade) → перейдите на вкладку **`Majestic Upscaler`**.
По умолчанию уже выставлены эталонные настройки (`DLSS Preset K`, `AdaptiveExp`, `HDR LED Guard`, `3D Motion Vectors`).

> **Совет для ноутбуков RTX (3050 / 4050 / 4060)**: если нужен максимальный FPS, выберите профиль **`Макс FPS`** или переключите пресет DLSS на **`E (CNN)`** — он почти вдвое легче для GPU, чем Transformer (`K`), и даёт заметный прирост кадров.

---

## Быстрые профили в меню

| Профиль | Режим DLSS | Резкость | LOD Bias | Для чего |
|---|---|---|---|---|
| **Кино** *(эталон)* | `Preset K` (Transformer) | `0.15` | `0.00` | Максимальная стабильность линий, проводов, заборов и LED-дисков |
| **Баланс** *(чёткость)* | `Preset K` (Transformer) | `0.22` | `-0.25` | Повышенная чёткость текстур, отлично с `Frame Scaling 0.833 / 0.750` |
| **Ночь** *(дождь)* | `Preset K` (Transformer) | `0.10` | `0.00` | Усиленная защита от мерцания мокрого асфальта и ночных отражений |
| **Макс FPS** *(быстрый)* | `Preset E` (CNN) | `0.00` | `-0.35` | Минимальная нагрузка на GPU (~1.0 мс на RTX 4050 Laptop) |

---

## Сборка из исходников

### Требования
- **Windows 10 / 11 x64**
- **Visual Studio 2022 / 2026** (C++20, MSVC x64) + **Windows SDK** (`fxc.exe`)
- **CMake 3.20+**

Заголовки **ReShade API** (`external/reshade/include`) и **Dear ImGui** (`external/imgui`), а также скомпилированные байткоды шейдеров (`src/generated/`) уже включены в репозиторий — проект собирается полностью автономно без внешних сабмодулей:

```powershell
git clone https://github.com/dxrk666/Majestic-Upscaler.git
cd Majestic-Upscaler

# (Опционально) перекомпилировать все 9 HLSL-шейдеров:
scripts\build_shaders.bat

# Сборка публичного релиза (x64, /W4, CFG/CET/ASLR/DEP):
cmake -S . -B build -DMAJESTIC_DEV_CAPTURE=OFF
cmake --build build --config Release
```

Готовый файл появится по пути `build\Release\Majestic_Upscaler.addon64`.

---

## Частые вопросы (FAQ)

<details>
<summary><b>1. Апскейлер пишет «MSAA» или не активируется</b></summary>

Отключите **MSAA** (и **FXAA / TXAA**) в настройках графики GTA V. Временное сглаживание работает по буферу глубины и цвета без MSAA.
</details>

<details>
<summary><b>2. Работает ли на видеокартах GTX / AMD / Intel?</b></summary>

Да! На картах без RTX выберите **AMD FSR 3.1** (требуются `FSR\amd_fidelityfx_dx12.dll` + `FSR\D3D12\D3D12Core.dll` из архива) или встроенный **Эталонный TAA** (вообще без внешних DLL).
</details>

<details>
<summary><b>3. Совместимо ли с Redux, NVE, QuantV и другими графическими модами?</b></summary>

Да. Аддон считывает реальную экспозицию сцены (`VS t1`) и глубину непосредственно из конвейера GTA V, поэтому корректно работает с Vanilla, Redux, NVE и QuantV.
</details>

<details>
<summary><b>4. Безопасно ли использовать на Majestic RP?</b></summary>

Аддон использует исключительно официальное API **ReShade 6** (работает только на уровне графических вызовов D3D11), не модифицирует игровую логику, не читает память игрока и не эмулирует ввод.
</details>

---

## Лицензия и благодарности

- Исходный код **Majestic Upscaler** распространяется под лицензией [MIT](LICENSE) — © 2026 **D666**.
- Построено на базе [ReShade API](https://github.com/crosire/reshade) (BSD-3-Clause) и [Dear ImGui](https://github.com/ocornut/imgui) (MIT).
- Опциональные библиотеки апскейлинга: NVIDIA DLSS (`nvngx_dlss.dll`) и AMD FidelityFX Super Resolution 3.1 (`amd_fidelityfx_dx12.dll`).
