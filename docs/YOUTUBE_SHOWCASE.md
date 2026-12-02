# Majestic Upscaler — YouTube Showcase Guide & Descriptions

Документация для демонстрационного видеоролика **Majestic Upscaler** (`out/demo/Majestic_Upscaler_Showcase.mp4`) в фирменном стиле **Majestic Studio** (`1920×1080`, `60 fps`, `44.0 с`, H.264 + AAC `192 kbps`, `-17 LUFS / -2.0 dBTP`).

---

## Готовое описание для YouTube (RU)

**Заголовок:**
```text
Majestic Upscaler v2.1.0 — NVIDIA DLSS / DLAA, AMD FSR 3.1 и TAA для GTA V Legacy & Majestic RP (ReShade 6 Add-on)
```

**Описание:**
```text
Majestic Upscaler — независимый open-source ReShade 6 D3D11 аддон для GTA V Legacy (и серверов вроде Majestic RP), добавляющий современное темпоральное сглаживание и апскейлинг напрямую поверх реальных HDR-буферов рендера DirectX 11:

• NVIDIA DLSS / DLAA (Preset E / J / K, Adaptive Exposure, HDR LED Guard, RCAS)
• AMD FSR 3.1 (D3D11 → D3D12 Interop, Reactive Mask, нативное сглаживание и апскейлинг)
• TAA (встроенный бэкенд без внешних DLL: Catmull-Rom + Karis YCoCg)
• 32 движущихся объекта с 3D Motion Vectors, поддержка Post FX: Стандарт / Высокие+ и всех форматов экрана (16:9, 16:10, 5:4, 4:3, 21:9, 32:9)
• Совместимость с Majestic Doctor для автопроверки установки и settings.xml

🔗 GitHub и релизы: https://github.com/dxrk666/Majestic-Upscaler
🩺 Majestic Doctor: https://github.com/dxrk666/Majestic-Doctor

Таймкоды:
0:00 — Интро: Majestic Upscaler v2.1.0 для GTA V Legacy и Majestic RP
0:07 — Под капотом: реальные буферы D3D11 (HDR Color, Depth, Motion Vectors → Output) и режимы DLSS / DLAA / FSR 3.1 / TAA
0:15 — Реальные кадры из игры: шторка «До / После» и 2.8x лупа деталей (DLAA и DLSS Upscaling в движении)
0:27 — Безопасность, ReShade 6 Add-on API, открытый исходный код и совместимость с Majestic Doctor
0:36 — Ссылки на GitHub и дисклеймер

---
Дисклеймер:
Majestic Upscaler — независимый некоммерческий проект от сообщества. Аддон не является официальным продуктом и никак не аффилирован с Majestic RP, Rockstar Games, Take-Two Interactive, alt:V, ReShade (crosire), NVIDIA или AMD. Все упомянутые названия, технологии (DLSS, FSR) и товарные знаки принадлежат их законным правообладателям.
Проект работает исключительно на уровне визуального рендеринга через официальный ReShade 6 Add-on API (DirectX 11), не модифицирует игровые файлы, не даёт игровых преимуществ и предоставляется «как есть» (AS IS) под лицензией MIT без каких-либо гарантий. Сторонние библиотеки (NVIDIA DLSS / AMD FSR) распространяются на условиях лицензий их правообладателей. Использование аддона на сторонних серверах осуществляется пользователем самостоятельно и на свой риск.
```

---

## YouTube Description (EN)

**Title:**
```text
Majestic Upscaler v2.1.0 — NVIDIA DLSS / DLAA, AMD FSR 3.1 & TAA for GTA V Legacy & Majestic RP (ReShade 6 Add-on)
```

**Description:**
```text
Majestic Upscaler is an independent open-source ReShade 6 D3D11 add-on for GTA V Legacy (and RP servers such as Majestic RP) that brings modern temporal anti-aliasing and upscaling directly to real DirectX 11 HDR render buffers:

• NVIDIA DLSS / DLAA (Preset E / J / K, Adaptive Exposure, HDR LED Guard, RCAS)
• AMD FSR 3.1 (D3D11 → D3D12 Interop, Reactive Mask, native AA & upscaling)
• TAA (built-in DLL-free backend: Catmull-Rom + Karis YCoCg)
• 32 moving-object 3D Motion Vectors, Post FX Normal & High+ support, and full aspect-ratio support (16:9, 16:10, 5:4, 4:3, 21:9, 32:9)
• Compatible with Majestic Doctor for installation and settings.xml checks

🔗 GitHub & Releases: https://github.com/dxrk666/Majestic-Upscaler
🩺 Majestic Doctor: https://github.com/dxrk666/Majestic-Doctor

Chapters:
0:00 — Intro: Majestic Upscaler v2.1.0 for GTA V Legacy & Majestic RP
0:07 — Under the Hood: real D3D11 buffers (HDR Color, Depth, Motion Vectors → Output) & DLSS / DLAA / FSR 3.1 / TAA
0:15 — Real In-Game Captures: Before / After swipe & 2.8x detail loupe (DLAA & high-speed DLSS Upscaling)
0:27 — Security, ReShade 6 Add-on API, open source & Majestic Doctor compatibility
0:36 — GitHub links & Disclaimer

---
Disclaimer:
Majestic Upscaler is an independent, non-commercial community project. This add-on is not an official product and is not affiliated with, endorsed by, or associated with Majestic RP, Rockstar Games, Take-Two Interactive, alt:V, ReShade (crosire), NVIDIA, or AMD. All product names, technologies (DLSS, FSR), logos, and trademarks are the property of their respective owners.
The project operates strictly at the visual rendering level via the official ReShade 6 Add-on API (DirectX 11), does not modify game files or provide any gameplay advantage, and is provided "AS IS" under the MIT License without warranties of any kind. Third-party binaries (NVIDIA DLSS / AMD FSR) are subject to their respective vendors' license terms. Use on third-party servers is at the user's own discretion and risk.
```

---

## Пересборка видеоролика / Rebuilding the Video

### Требования / Requirements
- **Python 3.10+** с пакетами `Pillow` и `NumPy`:
  ```powershell
  pip install pillow numpy
  ```
- **FFmpeg** (в `PATH` или установленный через `winget install Gyan.FFmpeg` — скрипт автоматически находит `ffmpeg.exe`).
- Шрифты Windows **Segoe UI** (`segoeui.ttf`, `seguisb.ttf`, `segoeuib.ttf`, `seguibl.ttf` из `C:\Windows\Fonts`).

### Базовая сборка / Standard Build
Скрипт [scripts/build_showcase_video.py](../scripts/build_showcase_video.py) автоматически читает версию из `CMakeLists.txt`, находит реальные дампы буферов рендера `MJFR` (`captures/` или `../captures/`, при отсутствии — использует резервные материалы из `docs/assets/`), рендерит 1080p60 видео и сводит звук в два прохода (`loudnorm` до `-17 LUFS` / `-2.0 dBTP`):

```powershell
python scripts/build_showcase_video.py
```

Готовый файл сохраняется в `out/demo/Majestic_Upscaler_Showcase.mp4` (папка `out/` исключена из git через `.gitignore`).

### Свой саундтрек / Custom Soundtrack (`custom_bgm`)
По умолчанию скрипт синтезирует мягкий тёплый dark-tech ambient (48 kHz stereo, аккордовые пэды + low-pass 1450–2100 Hz + sub-pad, `fade in` 1.5 с, `fade out` 2.5 с, `-17 LUFS`).

Чтобы использовать собственный трек без правки кода, просто положите файл по одному из путей:
- `out/demo/custom_bgm.mp3`
- `out/demo/custom_bgm.wav`

Скрипт автоматически подхватит пользовательский трек, подгонит длительность (зациклит при необходимости), применит плавные `fade in 1.5s` / `fade out 2.5s` и нормализует громкость до `-17 LUFS` (`TP <= -2.0 dB`).

### Дополнительные флаги CLI
```powershell
python scripts/build_showcase_video.py `
  --captures-dir "C:\path\to\captures" `
  --out "out\demo\Majestic_Upscaler_Showcase.mp4" `
  --ffmpeg "C:\path\to\ffmpeg.exe" `
  --preview-dir "out\demo\preview_keyframes"
```

### Технические параметры выходного файла
- **Видео:** `1920×1080`, `60 fps`, `44.0 с`, H.264 (`libx264`, High@4.2, CRF 17, `yuv420p`, BT.709, `+faststart`)
- **Аудио:** AAC `192 kbps`, `48 kHz`, stereo, `-17.0 LUFS`, True Peak `≤ -2.0 dBTP`
