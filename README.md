# IPSOS

IPSOS — учебная 32-битная операционная система на C и NASM. Проект развивается как экспериментальная ОС для QEMU: собственный BIOS-загрузчик, ядро i686, ATA PIO, VirtIO-GPU, терминал, оконная система, редактор, файловый менеджер и встроенный TinyCC.

## Хранение данных

Актуальная файловая система — **FAT32**. Ядро монтирует FAT32-раздел с LBA 2048, поддерживает файлы, каталоги и VFAT Long File Names. Старый API `ips_*` сохранён для совместимости приложений, но реализация IPSFS больше не собирается. Форматирование и миграция выполняются host-утилитой `tools/fat32_sync.py`; ядро никогда не форматирует неизвестный диск при старте.

Подробно: [README_FAT32.md](README_FAT32.md).

## Сборка и запуск

Требуются `make`, Python 3, NASM, `i686-elf-gcc`, `i686-elf-ld`, `i686-elf-objcopy` и `qemu-system-i386`.

```bash
# Регрессионные тесты host-синхронизации и in-system TCC
make test-fat32
make test-selfhost

# Собрать ядро, подготовить FAT32-образ и записать kernel/bootloader
make all

# Запустить готовый образ в QEMU
make run

# Проверить совпадение исходников host и guest
make sync-check
```

После работы QEMU `make run` автоматически импортирует изменения гостевых файлов из `/src/IPSOS` (по умолчанию `SYNC_AFTER_RUN=1`). При конфликте host/guest синхронизация остановится; принудительная замена гостевого дерева выполняется через `SYNC_FORCE=1 make sync-to-image`.

## Архитектурная документация

- [FAT32 и синхронизация](README_FAT32.md)
- [Self-hosting / встроенный make и TCC](README_SELF_HOSTING.md)
- [Graphics API](API_GFX.md)
- [VirGL / OpenGL subset](API_VIRGL_GL.md)
- [Window API](API_WINDOWS.md)

Старые заметки о переходах IPSFS и ранних исправлениях сохранены как история разработки; они не описывают текущий формат диска.

## Optional userland packages and HTTPS roadmap

The in-guest `make setup` command prepares system directories, builds the
currently available `browser`, `get`, and `imgview` apps, and writes
`/etc/ipsos/packages.conf`. Use `make apps` to rebuild those app binaries and
`make list` to see which packages are available or still planned. The existing
`make install` command remains the kernel-to-boot-slot installer.

The PNG/JPEG viewer is implemented as a standalone app. HTTPS/TLS, dependency
handling, security prerequisites and the package layout are tracked in
[`docs/TLS_IMAGE_VIEWER_INSTALLER.md`](docs/TLS_IMAGE_VIEWER_INSTALLER.md).
Optional upstream source downloads are separate from the kernel build; run
`make fetch-deps` on a host with network access. See
[`external/README.md`](external/README.md).
