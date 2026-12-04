# Лабораторная №4 — наложение теней, вариант 3

Текстурированный параллелепипед 2.0 × 1.5 × 1.0 отбрасывает тень на пол.
Карта глубины 1024 × 1024 обновляется каждый кадр через Dynamic Rendering.
Сохранены камера, обе проекции, преобразования фигуры и освещение Блинна–Фонга.
Реализована базовая часть задания на оценку 3, без сглаживания теней.

## Сборка и запуск на macOS

Нужны компилятор C++20 (Apple Command Line Tools), CMake 3.20+, Ninja и
официальный [Vulkan SDK LunarG 1.4.321.0](https://vulkan.lunarg.com/sdk/home#mac)
с MoltenVK. Нужна поддержка Vulkan 1.3 и `dynamicRendering`.
Установите SDK в `~/VulkanSDK/1.4.321.0`.
GLFW, ImGui, vk-bootstrap, VulkanMemoryAllocator, GLM и stb_image загружает CMake;
для первой конфигурации нужен интернет. Шейдеры компилируются через `glslc`.

Из корня проекта:

```sh
./scripts/build-macos.sh
./scripts/run-macos.sh
```

Скрипты подключают SDK автоматически. Если рядом с репозиторием есть личный
`../vulkan-env.sh`, используется он; иначе — `setup-env.sh` из установленного SDK.
Для другого расположения задайте `CG_VULKAN_ENV` с путём к скрипту окружения.

Можно собрать и без вспомогательных скриптов:

```sh
source "$HOME/VulkanSDK/1.4.321.0/setup-env.sh"
cmake --preset debug
cmake --build build-debug --parallel
./build-debug/vulkan-starter-app
```

Запускайте из корня проекта: пути к шейдерам и `assets/tiles.png` относительные.
Текстура плитки создана для этой работы и загружается из файла при запуске.
Вместо `debug` можно выбрать `release` и каталог `build-release`.
Сборка проверена на Intel macOS Tahoe 26.7.3 с SDK 1.4.321.0/MoltenVK.

## Windows и Linux

Сохранены пресеты исходного [Vulkan Starter App](https://github.com/vladeemerr/vulkan-starter-app):
`debug` для Linux, `msvc-debug` для Visual Studio 2022 и `mingw-debug` для MinGW.
После настройки Vulkan SDK выполните `cmake --preset <имя пресета>`, затем
`cmake --build build-debug --parallel`. Для release используйте соответствующий
release-пресет и `build-release`. Эта лабораторная на Windows/Linux не проверялась.

## Управление

В панели ImGui:

- Object: Position, Rotation, Scale; Reset возвращает фигуру и Perspective.
- Camera: положение, Yaw/Pitch, проекция и FOV; Reset Camera возвращает камеру.
  В Orthographic вместо FOV настраивается размер области обзора.
- Directional light: направление лучей, цвет и интенсивность.
- Shadows: Shadow coverage — половина ширины и высоты области карты теней;
  Depth bias — сдвиг глубины при сравнении, уменьшающий самозатенение.
- Material: Albedo tint (оттенок текстуры), Specular color и Shininess.
- Ambient light: цвет и интенсивность фонового света.

Панель можно прокручивать, разделы — сворачивать. Параметры меняются сразу,
изменение размера окна поддерживается.
