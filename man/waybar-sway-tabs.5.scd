waybar-sway-tabs(5)

# NAME

waybar - Sway tabs module

# DESCRIPTION

*sway/tabs* shows one button per tab on the visible workspace of the bar's
output. The workspace must be tabbed or contain a single tabbed group reached
through splits with only one child. The module hides when there are no such tabs.
It leaves Sway's own title bars unchanged.

Each button displays the application icon and title. For a tab containing
several windows, the last focused window supplies the icon and title.
Click a button to focus that window. Middle-click closes a single window and has
no effect on a tab containing a group. Scroll to reach tabs that do not fit.

Sway may change layouts without sending a window or workspace event.
The module also updates on key bindings and IPC ticks. Scripts can request a
refresh with *swaymsg -t send_tick* after changing the layout.

# CONFIGURATION

Addressed by *sway/tabs*

*icon-size*: ++
	typeof: integer ++
	default: 18 ++
	Size of the application icons in pixels.

*icon-theme*: ++
	typeof: string or array ++
	Additional icon themes to search before the default theme.

*app_ids-mapping*: ++
	typeof: object ++
	Map application IDs or XWayland classes to desktop file IDs for icon lookup.

*tooltip*: ++
	typeof: bool ++
	default: true ++
	Show the full title on hover.

*expand*: ++
	typeof: bool ++
	default: false ++
	Allow the module to use the remaining space and expand the buttons.

# EXAMPLES

```
"modules-left": ["sway/workspaces", "sway/tabs"],
"sway/tabs": {
    "expand": true,
    "icon-size": 16,
    "app_ids-mapping": {"footclient": "foot"}
}
```

# STYLE

- *#tabs*
- *#tabs button*
- *#tabs button.active* for the focused tab
- *#tabs button.current* for the visible tab when focus is elsewhere
- *#tabs button.urgent* for a tab requesting attention
