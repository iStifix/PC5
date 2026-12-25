# PC5 · iStifix

<p align="center"><img src="art/icon0.png" width="144" alt="PC5"></p>

**Запуск собственных Windows-игр на PS5 с поддержкой homebrew.** Этот форк [PC5](https://github.com/bornaradusin/PC5) развивает графический стек, управление общей памятью и библиотеку игр. Игры и коммерческие файлы Lossless Scaling в репозиторий не входят.

[Скачать исходники](https://github.com/iStifix/PC5/archive/refs/heads/main.zip) · [Сообщить о проблеме](https://github.com/iStifix/PC5/issues) · [Справка оригинального проекта](https://github.com/bornaradusin/PC5/wiki)

## Как собрать на Windows

1. Один раз откройте Терминал от имени администратора и выполните `wsl --install -d Ubuntu-24.04`. Если Windows попросит перезагрузку, перезагрузитесь. Откройте Ubuntu и создайте имя пользователя и пароль. Если Ubuntu 24.04 в WSL 2 уже настроена, переходите к следующему шагу.
2. Скачайте исходники по ссылке выше, распакуйте ZIP в папку и дважды щёлкните **`build-pc5.cmd`**.
3. Нажмите **1**, чтобы найти свою `Lossless.dll` в Steam, **2**, чтобы указать файл вручную, или **3** для сборки без LSFG. Если мастер предложит установить пакеты, подтвердите и введите пароль Ubuntu. Во время ввода пароль не отображается.

Первой сборке нужны интернет, свободное место на диске Linux и несколько часов. Результат появится в папке **`release`** рядом со скриптом.

| Файл | Когда использовать |
| --- | --- |
| **PPSA11018-Release.zip** | Для игры. Без записи журналов сеансов и фоновой телеметрии PC5. Счётчик FPS и время кадра можно включить в настройках. |
| **PPSA11018-Debug.zip** | Для диагностики. Включает журналы, счётчики и трассировку. Измерения могут влиять на скорость. |

**Linux** · На Ubuntu 24.04 или Debian 13 для x86-64 запустите из папки проекта `bash build-pc5.sh`. Параметр `--check` проверяет окружение без сборки. Контрольные суммы лежат рядом с архивами.

### Где взять Lossless.dll

В Steam откройте **Lossless Scaling → Управление → Просмотреть локальные файлы**. Выберите оригинальную `Lossless.dll` из установленной версии 3.3.0.0. Мастер проверяет контрольную сумму. Если версия не подходит, можно собрать PC5 без LSFG.

С личной DLL оба архива включают оригинальный файл и подготовленный граф `lsfg4.ngp`. Во время игры PC5 выполняет граф на Vulkan. **Не публикуйте личные архивы, DLL и полученные из неё данные.** Публичные сборки исключают эти файлы.

## Первый запуск

Закройте PC5. Распакуйте один архив и перенесите папку `PPSA11018` на консоль обычным для вашей установки homebrew способом. Сохраните права на исполнение файлов. Для установки с USB положите папку с установленной игрой на накопитель exFAT и откройте в PC5 раздел установки.

| Управление | Действие |
| --- | --- |
| ↓ на главной | Открыть карточку игры с описанием, языками и снимками из Steam |
| L2 / R2 | Листать снимки в карточке |
| ↑ или «Назад» | Вернуться к обложкам |
| ✕ / △ | Запустить игру / открыть её настройки |
| Сенсорная панель + Options, 2 секунды | Выйти из игры |

По умолчанию выбран **DualSense**. Проверка обновлений при запуске выключена. Явно сохранённые настройки сохраняют приоритет. Для обновления этого форка используйте архивы из его исходников.

## Что изменено в форке

- **Общая память CPU и GPU.** PC5 повторно использует физические блоки и освобождает файловые страницы, которые можно заново прочитать. Часть редко используемых данных CPU остаётся в оперативной памяти в сжатом виде. Исходные блоки возвращаются в общий пул, откуда их могут получить CPU и GPU. Экономия зависит от содержимого страниц. При нехватке памяти PC5 также использует асинхронную подкачку на SSD.
- **Vulkan и Direct3D.** RADV передаёт командные буферы через AGC. DXVK и VKD3D-Proton используют оптимизации дескрипторов, временных ресурсов, очередей и синхронизации. Команды, зависящие от завершения GPU, сохраняют свои барьеры и сроки жизни ресурсов.
- **Lossless Scaling Frame Generation.** В локальной сборке доступны режимы x2 и x3 для совместимых игр с выводом в SDR и HDR10. PC5 разделяет игровые и служебные поверхности. Генерация кадров увеличивает частоту вывода и может добавлять задержку. PC5 сверяет очередь с показанными кадрами VideoOut и принимает новые данные DualSense между основными опросами. В Debug реальные и сгенерированные кадры учитываются отдельно.
- **FSR 4 INT8.** Поддерживается совместимый 64-битный интерфейс FidelityFX. Выберите FSR в игре. Фактическая модель и входное разрешение видны в Debug. Встроенные в игру реализации FSR без поддерживаемого интерфейса сохраняют собственный алгоритм.
- **HDR10, экспериментально.** Нужны активный HDR на совместимом дисплее, поддержка игры и 10-битная поверхность PQ. PC5 проверяет возможности VideoOut без изменения системных настроек. При выводе HDR10 сохраняется исходный цветовой диапазон игры. LSFG поддерживает 10-битный вывод PQ на совместимых поверхностях. После нескольких смен разрешения и цветового режима может понадобиться перезапуск игры.
- **Библиотека.** Карточка использует Steam App ID и язык PC5. Если Steam доступен, она показывает описание, жанры, дату выпуска, поддерживаемые языки, галерею и оценку Metacritic, когда она есть. Описание и снимки сохраняются после первой загрузки и доступны без сети. Разные языки могут иметь свои карточки. Перед запуском игры PC5 освобождает память галереи. При удалении игры он удаляет с диска и кэш карточки.

<details>
<summary>Авторы, репозитории и лицензии</summary>

Спасибо **bornaradusin** за [оригинальный PC5](https://github.com/bornaradusin/PC5), всем авторам, переводчикам и тестировщикам проекта. Полная [история изменений](https://github.com/iStifix/PC5/commits/main/) и [список участников](https://github.com/iStifix/PC5/graphs/contributors) сохраняют авторство. За изменения в этом форке отвечают его разработчики.

Отдельно благодарим [Manuel Pereira](https://github.com/mpereiraesaa) за prospero-win и платформенные библиотеки, [mihawk-99](https://github.com/mihawk-99) за переносы Wine и Mesa, [Youss Riaal](https://github.com/youss17x) за графические патчи и совместимость Wine, [marckaraujo](https://github.com/marckaraujo) за Steam и файловые отображения, [Hauntix](https://github.com/Hauntix) за исправления RADV и управления, [Zak Peirce](patches/prospero-win/0094-PC5-a-refused-reservation-names-what-holds-the-range.patch) за диагностику резервирования адресов, [lavavex](https://github.com/lavavex) за журналирование NFS Black Box, [SuperLeiyan](https://github.com/SuperLeiyan) за видео, контроллеры и ярлыки, [Leo Lobato](https://github.com/leolobato) за патчи FAudio, Wine и VideoOut. В состав исправлений Playden входит [работа Manuel Preibisch над эффектами Direct3D](patches/prospero-win/0066-PC5-Wine-fixes-from-Playden-s-prospero-win-Godot-s-O.patch).

- **Платформа и Wine** · [mpereiraesaa/prospero-win](https://github.com/mpereiraesaa/prospero-win), [mpereiraesaa/ps5-native-app-boilerplate](https://github.com/mpereiraesaa/ps5-native-app-boilerplate), [mpereiraesaa/PS5-Lapy-JB-Daemon](https://github.com/mpereiraesaa/PS5-Lapy-JB-Daemon), [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk), [mihawk-99/PS5_PayloadSDK](https://github.com/mihawk-99/PS5_PayloadSDK), [mihawk-99/PS5_MihawkOS](https://github.com/mihawk-99/PS5_MihawkOS), [leolobato/prospero-win](https://github.com/leolobato/prospero-win), [wine-mirror/wine](https://github.com/wine-mirror/wine), [ValveSoftware/wine](https://github.com/ValveSoftware/wine), [madewokherd/wine-mono](https://github.com/madewokherd/wine-mono), [heydemoura/ps5-forwarder-format](https://github.com/heydemoura/ps5-forwarder-format).
- **Графика и трансляция шейдеров** · [mpereiraesaa/PS5_Vulkan](https://github.com/mpereiraesaa/PS5_Vulkan), [mpereiraesaa/PS5_Mesa](https://github.com/mpereiraesaa/PS5_Mesa), [mihawk-99/PS5_Mesa](https://github.com/mihawk-99/PS5_Mesa), [leolobato/PS5_Mesa](https://github.com/leolobato/PS5_Mesa), [mpereiraesaa/dxvk](https://github.com/mpereiraesaa/dxvk), [doitsujin/dxvk](https://github.com/doitsujin/dxvk), [HansKristian-Work/vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton), [HansKristian-Work/dxil-spirv](https://github.com/HansKristian-Work/dxil-spirv), [doitsujin/dxbc-spirv](https://github.com/doitsujin/dxbc-spirv), [GPUOpen-LibrariesAndSDKs/AGS_SDK](https://github.com/GPUOpen-LibrariesAndSDKs/AGS_SDK), [KhronosGroup/Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), [KhronosGroup/SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools), [KhronosGroup/SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers), [KhronosGroup/SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross), [KhronosGroup/glslang](https://github.com/KhronosGroup/glslang).
- **Масштабирование, экспозиция, RCAS и инструменты LSFG** · [HSgod/Prism5](https://github.com/HSgod/Prism5), [windystrife/ps5-vicefx](https://github.com/windystrife/ps5-vicefx), [GPUOpen-LibrariesAndSDKs/FidelityFX-SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK), [Swordpdf/ps5-fgng](https://github.com/Swordpdf/ps5-fgng).
- **Алгоритмы сжатия памяти** · [исследования Скотта Каплана о сжатом кэшировании](https://sfkaplan.people.amherst.edu/papers/index.html), [Base-Delta-Immediate](https://people.inf.ethz.ch/omutlu/pub/bdi-compression_pact12.pdf), [Ariadne](https://arxiv.org/abs/2502.12826), [формат блоков LZ4](https://github.com/lz4/lz4/blob/dev/doc/lz4_Block_format.md). В PC5 используется собственный формат страниц.
- **Предыдущие реализации генерации кадров** · [Swordpdf/ps5-framegen](https://github.com/Swordpdf/ps5-framegen), [mihawk-99/PS5_MihawkGen](https://github.com/mihawk-99/PS5_MihawkGen).
- **Архитектурные решения и материалы по HDR** · [Michele-M-Media/D3d12-AGC](https://github.com/Michele-M-Media/D3d12-AGC), [KrisEnigma/PS5_Mesa](https://github.com/KrisEnigma/PS5_Mesa), [punktfunk/client-ps5](https://github.com/punktfunk/client-ps5).
- **Аудио, видео, форматы и инструменты** · [FFmpeg/FFmpeg](https://github.com/FFmpeg/FFmpeg), [kcat/openal-soft](https://github.com/kcat/openal-soft), [mackron/dr_libs](https://github.com/mackron/dr_libs), [lieff/minimp3](https://github.com/lieff/minimp3), [nothings/stb](https://github.com/nothings/stb), [nayuki/QR-Code-generator](https://github.com/nayuki/QR-Code-generator), [Mbed-TLS/mbedtls](https://github.com/Mbed-TLS/mbedtls), [madler/zlib](https://github.com/madler/zlib), [facebook/zstd](https://github.com/facebook/zstd), [ip7z/7zip](https://github.com/ip7z/7zip), [mstorsjo/llvm-mingw](https://github.com/mstorsjo/llvm-mingw), [Detanup01/gbe_fork](https://github.com/Detanup01/gbe_fork).
- **В составе декодера Zstandard** · [FiniteStateEntropy](https://github.com/Cyan4973/FiniteStateEntropy), [xxHash](https://github.com/Cyan4973/xxHash) и фрагменты, отмеченные в [исходном коде](title/third_party/zstd/zstddeclib.c) ссылками на [Folly](https://github.com/facebook/folly) и [HighwayHash](https://github.com/google/highwayhash).
- **Шрифты и локализация** · [fribidi/fribidi](https://github.com/fribidi/fribidi), [rsms/inter](https://github.com/rsms/inter), [liberationfonts/liberation-fonts](https://github.com/liberationfonts/liberation-fonts), [notofonts/noto-fonts](https://github.com/notofonts/noto-fonts), [notofonts/noto-cjk](https://github.com/notofonts/noto-cjk), [aosp-mirror/platform_frameworks_base](https://github.com/aosp-mirror/platform_frameworks_base).

Отдельная благодарность сообществам [Wine](https://gitlab.winehq.org/wine/wine), [Mesa](https://gitlab.freedesktop.org/mesa/mesa), [FreeType](https://freetype.org/), [GnuTLS](https://www.gnutls.org/), [Nettle](https://www.lysator.liu.se/~nisse/nettle/), [FAudio](https://github.com/FNA-XNA/FAudio), [Mozilla и curl](https://curl.se/docs/caextract.html), а также авторам остальных компонентов из комплектов исходников. Спасибо [Pharaoh2k/ps5debug-NG](https://github.com/Pharaoh2k/ps5debug-NG) за инструмент диагностики и разработчикам [Lossless Scaling](https://store.steampowered.com/app/993090/) за технологию генерации кадров.

Метаданные и изображения предоставляют Steam, GOG, PCGamingWiki, Wikidata и SteamGridDB. Права на изображения, игры и коммерческое ПО принадлежат их владельцам.

Код PC5 распространяется по [GPL-3.0-or-later](LICENSE). Патчи к prospero-win и Wine сохраняют LGPL-2.1-or-later. Для остальных патчей и зависимостей применяются лицензии из их исходников. См. [лицензию моделей AMD](tools/pc5-fsr4/AMD-LICENSE.md), [происхождение шейдеров](tools/pc5-fsr4/README.md), [уведомление LSFG](tools/pc5-lsfg/NOTICE.md), а также `SOURCES.txt` и `LICENSES` в сборке. Для комплекта открытых исходников предусмотрена команда `bash tools/build.sh bundle` после сборки.

</details>

PC5 — независимый проект. Sony, Valve, AMD и авторы сторонних компонентов не выпускают и не поддерживают этот форк.
