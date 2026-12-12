test_inc = include_directories('../include')

test_dep = [
    catch2,
    fmt,
    gtkmm,
    jsoncpp,
    spdlog,
]

test_src = files(
    'main.cpp',
    'config.cpp',
    'taskbar_dnd.cpp',
    'fit_label.cpp',
    'icon_manager.cpp',
    'sway_workspace_tooltip.cpp',
    '../src/config.cpp',
    '../src/modules/sway/workspace_tooltip.cpp',
)

waybar_test = executable(
    'waybar_test',
    test_src,
    dependencies: test_dep,
    include_directories: test_inc,
)

test(
    'waybar',
    waybar_test,
    workdir: meson.project_source_root(),
)

subdir('utils')
subdir('hyprland')
