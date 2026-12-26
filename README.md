# unplayer
Simple music player for Sailfish OS

## Building
1. Clone repo:
```sh
git clone https://github.com/kan-ibal/harbour-unplayer
cd unplayer
git submodule update --init
```
2. Install Sailfish SDK
3. Rad [this](https://sailfishos.org/wiki/Tutorial_-_Building_packages_-_advanced_techniques) tutorial to learn how to use `sfdk` tool.
4. Build package:
```sh
cd /path/to/sources
sfdk config target=<target name, e.g.SailfishOS-4.6.0.13-aarch64> && sfdk -p -d build ./
or
sfdk config target=<target name, e.g.SailfishOS-4.6.0.13-aarch64> && sfdk build ./
```
5. Built RPMs will be in the `RPMS` directory.

## Translations
[![Translation status](https://hosted.weblate.org/widgets/unplayer/-/svg-badge.svg)](https://hosted.weblate.org/engage/unplayer/?utm_source=widget)

Translations are managed on [Hosted Weblate](https://hosted.weblate.org/projects/unplayer/translations).

