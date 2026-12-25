# MayBi SceneHost

Движок живых обоев для [MayBi](https://github.com/dimoniktopik229-web/MayBi): открывает сцены Wallpaper Engine и отдаёт готовые кадры. Это отдельная программа `MayBi.SceneHost.exe`, MayBi запускает её сам.

## Откуда код

- `engine/` рисует сцены. Взят из [WPE Baker 2.1.2](https://github.com/isshiki-works/wallpaper-engine-baker), который вырос из [open-wallpaper-engine](https://github.com/waywallen/open-wallpaper-engine). Спасибо авторам обоих проектов.
- `companion/` программа для MayBi поверх движка. Протокол описан в `companion/README.md`.
- `scripts/` сборка, тоже из WPE Baker.
- Что изменено в чужих файлах и когда: `CHANGES.md`.

## Лицензия

`engine/` и `companion/` под GPL-2.0-only (`LICENSE`). Скрипты под MIT (`LICENSE-WPE-Baker-MIT.txt`). Остальное в `THIRD-PARTY-NOTICES.md` и `licenses-extra/`.
Кто раздаёт готовую программу, раздаёт рядом и исходники той же версии.

Файлов Wallpaper Engine и сцен из Мастерской здесь нет и быть не должно. Пробные сцены в тестах свои.

## Сборка

GitHub Actions собирает программу на каждый PR: `.github/workflows/ci.yml`. На своём ПК то же самое делают `scripts/ci-prepare.py` и `scripts/ci-build.py` (Windows, Python 3.12, Git for Windows, путь без пробелов).

Выпуск новой версии делается в MayBi-Releases и только по решению владельца.
