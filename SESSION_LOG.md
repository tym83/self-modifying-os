# Session log — self-modifying-os (started 2026-12-06)

## Цель
Веха 0 дизайна (docs/design.ru.md): x86-ВМ с mklinux на кластере воркшопов делится на три участка через kerf, в каждом своё ядро, ядра обмениваются письмами; один участок перезагружается в новое ядро при работающих соседях; kmorph передаёт машину сменщику.

## Текущее состояние
- Дизайн-док: in-review, идёт контрольный проход security/SRE/red team.
- Стенд: создаётся tenant `selfos` в tenant-root (KUBECONFIG=~/workshop.txt, контекст admin@workshop), ВМ `m0` Ubuntu 24.04.

## Следующий шаг
Создать tenant selfos и ВМ m0, поставить mklinux 7.0.14-mk6 и kerf.

## Журнал
### 06.12 — старт
Найден живой проект multikernel (github.com/multikernel): mklinux v7.0.14-mk6 (пакеты deb/rpm), kerf (участки), kmorph (передача машины сменщику). Jailhouse не нужен.
