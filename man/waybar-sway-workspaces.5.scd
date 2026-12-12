waybar-sway-workspaces(5)

# NAME

waybar - sway workspaces module

# DESCRIPTION

The *workspaces* module displays the currently used workspaces in Sway.

# CONFIGURATION

Addressed by *sway/workspaces*

*all-outputs*: ++
	typeof: bool ++
	default: false ++
	If set to false, workspaces will only be shown on the output they are on. If set to true all workspaces will be shown on every output.

*format*: ++
	typeof: string ++
	default: {value} ++
	The format, how information should be displayed.

*format-for-negative-index*: ++
	typeof: string ++
	default: *format* ++
	An alternative format, which will be used for workspaces with no explicit or negative index ("num" in sway terms). Requires *format* to be set.

*format-icons*: ++
	typeof: array ++
	Based on the workspace name and state, the corresponding icon gets selected. See *icons*.

*disable-scroll*: ++
	typeof: bool ++
	default: false ++
	If set to false, you can scroll to cycle through workspaces. If set to true this behaviour is disabled.

*reverse-scroll*: ++
	typeof: bool ++
	default: false ++
	If set to false, scrolling up will switch to the previous workspace and scrolling down will switch to the next workspace. If set to true, the behavior will be reversed.

*disable-click*: ++
	typeof: bool ++
	default: false ++
	If set to false, you can click to change workspace. If set to true this behaviour is disabled.

*smooth-scrolling-threshold*: ++
	typeof: double ++
	Threshold to be used when scrolling.

*disable-scroll-wraparound*: ++
	typeof: bool ++
	default: false ++
	If set to false, scrolling on the workspace indicator will wrap around to the first workspace when reading the end, and vice versa. If set to true this behavior is disabled.

*enable-bar-scroll*: ++
	typeof: bool ++
	default: false ++
	If set to false, you can't scroll to cycle throughout workspaces from the entire bar. If set to true this behaviour is enabled.

*disable-markup*: ++
	typeof: bool ++
	default: false ++
	If set to true, button label will escape pango markup.

*current-only*: ++
	typeof: bool ++
	default: false ++
	If set to true. Only focused workspaces will be shown.

*ignore-workspaces*: ++
	typeof: array ++
	default: empty ++
	List of regular expressions. Workspaces whose name matches any of the given patterns are not shown.

*persistent-workspaces*: ++
	typeof: json (see below) ++
	default: empty ++
	Lists workspaces that should always be shown, even when non-existent

*on-update*: ++
	typeof: string ++
	Command to execute when the module is updated.

*disable-auto-back-and-forth*: ++
	typeof: bool ++
	Whether to disable *workspace_auto_back_and_forth* when clicking on workspaces. If this is set to *true*, clicking on a workspace you are already on won't do anything, even if *workspace_auto_back_and_forth* is enabled in the Sway configuration.

*no-switch-output*: ++
	typeof: bool ++
	Whether to disable switching output when clicking on workspaces. If this is set to *true*, then clicking on a workspace on a different output will bring it to the current output instead of switching to that output.

*alphabetical_sort*: ++
	typeof: bool ++
	Whether to sort workspaces alphabetically. Please note this can make "swaymsg workspace prev/next" move to workspaces inconsistent with the ordering shown in Waybar.

*custom-sort*: ++
	typeof: array ++
	default: [] ++
	Defines an explicit ordering for workspace names. Entries earlier in the array appear first. Both full names and the trimmed portion after ":" are matched. Any workspace not listed here falls back to the default ordering (or alphabetical ordering when *alphabetical_sort* is true).

warp-on-scroll: ++
	typeof: bool ++
	default: true ++
	If set to false, you can scroll to cycle through workspaces without mouse warping being enabled. If set to true this behaviour is disabled.

*window-rewrite*: ++
	typeof: object ++
	Regex rules to map window class to an icon or preferred method of representation for a workspace's window.
	Keys are the rules, while the values are the methods of representation.
	Rules may specify `class<...>`, `title<...>`, or both in order to fine-tune the matching.
	You may assign an empty value to a rule to have it ignored from generating any representation in workspaces.
	For Wayland windows `class` is matched against the `app_id`, and for X11 windows against the `class` property.

*window-rewrite-default*:
	typeof: string ++
	default: "?" ++
	The default method of representation for a workspace's window. This will be used for windows whose classes do not match any of the rules in *window-rewrite*.

*format-window-separator*: ++
	typeof: string ++
	default: " " ++
	The separator to be used between windows in a workspace.

*tooltip*: ++
	typeof: bool ++
	default: true ++
	Show native per-workspace tooltips on hover.

*tooltips*: ++
	typeof: object ++
	Workspace tooltip formats. Supports *{workspace}*, *{name}*, *{index}*, *{output}*, *{icon}* and *{windows}*. *{windows}* uses *tooltip-format-window*, independently of *window-rewrite*. Defaults to "{workspace}:\n{windows}" for occupied workspaces and "{workspace}" for empty ones. An empty format disables the matching tooltip. See *TOOLTIPS* for selection order.

*tooltip-format-window*: ++
	typeof: string ++
	default: "{class} — {title}" ++
	Format for each window in the tooltip. *{title}* is the full window title; *{class}* is the Wayland app_id or XWayland class; *{instance}* is the XWayland instance, falling back to app_id for native Wayland windows. Missing fields are empty. *{icon}* is the font glyph selected by *tooltip-window-icons*, not the workspace icon. Does not affect button labels or require *window-rewrite*.

*tooltip-title-rewrite*: ++
	typeof: object ++
	default: {} ++
	Regex replacements applied only to window titles in tooltips, before markup escaping. Uses Waybar's rewrite semantics: case-insensitive ECMAScript regular expressions matching the entire title, with capture replacements such as "$1". Rules run in JSON member-name order, each using the previous result. Invalid rules and non-string replacements are ignored. Does not alter Sway titles, button labels, classes or instances. For example, "(.*) — .*": "$1" removes the last spaced em dash and everything after it. Regex matching is byte-oriented; avoid negated character classes containing multibyte characters such as an em dash.

*tooltip-window-icons*: ++
	typeof: object ++
	default: {} ++
	Maps window identifiers to font glyphs for *{icon}* in *tooltip-format-window*. Lookup uses exact, case-sensitive matches against Wayland app_id or XWayland class first, then instance, then the key "default". Empty identifiers and non-string entries are skipped. An empty string suppresses the icon without falling back; if nothing matches, the icon is empty. Values may contain Pango markup and are not processed as format strings. This mapping is independent of *format-icons* and *window-rewrite*. The chosen glyph must be available in your font.

*tooltip-window-separator*: ++
	typeof: string ++
	default: "\n" ++
	Separator between tooltip window entries, with no trailing separator.

*expand*: ++
	typeof: bool ++
	default: false ++
	Enables this module to consume all left over space dynamically.

*output-classes*: ++
	typeof: array ++
	Specify additional CSS classes to be added to workspace indicators based on the output on which the associated workspace is located.
	Keys are output names and values are class names like *${output}: {output-class}*.
	Assignment in config is used to keep the stylesheet independent of the available outputs.


# FORMAT REPLACEMENTS

The following replacements apply to button formats. For tooltip replacements, see *TOOLTIPS*.

*{value}*: Name of the workspace, as defined by sway.

*{name}*: Number stripped from workspace value.

*{icon}*: Icon, as defined in *format-icons*.

*{index}*: Index of the workspace.

*{output}*: Output where the workspace is located.

*{windows}*: Result from window-rewrite

# TOOLTIPS

*{workspace}* is the full workspace name, as defined by Sway. It is available in workspace tooltip formats, not per-window formats. *{name}* is the workspace name with its number stripped. *{index}*, *{output}* and *{icon}* have the same meaning as in button formats. Use "{windows}" alone to omit the workspace heading.

The first configured string matching the following order is used:

- *urgent:<workspace name>*, then *urgent*, when urgent.
- *focused:<workspace name>*, then *focused*, when focused.
- Full workspace name, then the name with its number stripped.
- *visible*, when visible.
- *empty*, when there are no windows (including empty persistent workspaces).
- *persistent*, for persistent placeholders.
- *default*.

If none matches, the built-in occupied or empty format is used. Focus and urgency include nested tiled and floating windows. Tooltip content is refreshed from the Sway tree on workspace and window events, including title changes.

Long tooltip lines are ellipsized at the end instead of wrapping, at approximately 70 characters of width. Line breaks in application-provided fields are replaced by spaces; newlines in configured formats and separators are preserved. Safety limits bound long entries independently so one excessive title does not discard later windows; an overall character and line limit still applies. The underlying title is not shortened before rewriting.

Formats are validated and title-rewrite regexes are compiled when the module is created. Invalid format strings disable tooltips for that module and produce one warning, rather than warnings on every window event.

Formats, separators and configured icons may contain Pango markup. Workspace names, output names, window classes, instances and titles are escaped before substitution, independently of *disable-markup* (which only controls button labels). Workspace-level *{icon}* uses *format-icons* as in button formats; per-window *{icon}* uses *tooltip-window-icons*.

For example, keep buttons compact while listing window titles on hover. The Firefox rewrite removes only the trailing " — Mozilla Firefox", preserving any em dashes in the page title. For example, "Project — notes — Mozilla Firefox" becomes "Project — notes". Rewrites apply to titles from all applications, so matching the specific suffix avoids stripping unrelated title text.

This example uses Firefox's Wayland app_id "org.mozilla.firefox". Some packages use "firefox" instead; icon keys must match the app_id (or XWayland class) reported by Sway exactly.

```
"sway/workspaces": {
	"format": "{icon}",
	"tooltip": true,
	"tooltips": {
		"default": "{name}:\n{windows}",
		"empty": "{name}"
	},
	"tooltip-format-window": "{icon} {title} [{instance}]",
	"tooltip-title-rewrite": {
		"(.*) — Mozilla Firefox": "$1"
	},
	"tooltip-window-icons": {
		"org.mozilla.firefox": "",
		"foot": "",
		"default": ""
	},
	"tooltip-window-separator": "\n",
	"format-icons": {"default": "", "focused": ""}
}
```

# ICONS

Additional to workspace name matching, the following *format-icons* can be set.

- *default*: Will be shown, when no string matches are found.
- *urgent*: Will be shown, when workspace is flagged as urgent
- *focused*: Will be shown, when workspace is focused
- *persistent*: Will be shown, when workspace is persistent.
- *high-priority-named*: Icons by names will be shown always for those workspaces, independent by state.

# PERSISTENT WORKSPACES

Each entry of *persistent_workspace* names a workspace that should always be shown.
Associated with that value is a list of outputs indicating *where* the workspace should be shown,
an empty list denoting all outputs.

```
"sway/workspaces": {
	"persistent-workspaces": {
		"3": [], // Always show a workspace with name '3', on all outputs if it does not exist
		"4": ["eDP-1"], // Always show a workspace with name '4', on output 'eDP-1' if it does not exist
		"5": ["eDP-1", "DP-2"] // Always show a workspace with name '5', on outputs 'eDP-1' and 'DP-2' if it does not exist
		"6": ["MonitorMaker 3000 ABC0123"], // Always show a workspace with name '6' on outputs with an identifier 'MonitorMaker 3000 ABC0123' (usually a triple of vendor/model/serial)
	}
}
```

n.b.: the list of outputs can be obtained from command line using *swaymsg -t get_outputs*

# EXAMPLES

```
"sway/workspaces": {
	"disable-scroll": true,
	"all-outputs": true,
	"format": "{name}: {icon}",
	"format-icons": {
		"1": "",
		"2": "",
		"3": "",
		"4": "",
		"5": "",
		"high-priority-named": [ "1", "2" ],
		"urgent": "",
		"focused": "",
		"default": ""
	}
}
```

```
"sway/workspaces": {
  "format": "<span size='larger'>{name}</span> {windows}",
  "format-window-separator": " | ",
  "window-rewrite-default": "{name}",
  "window-rewrite": {
    "class<firefox>": "",
    "class<kitty>": "k",
	"title<.* - (.*) - VSCodium>": "codium $1"  // captures part of the window title and formats it into output
  }
}
```

```
"sway/workspaces": {
	"format": "{index} - {name}",
	"format-for-negative-index": "{name}"
}
```

# Style

- *#workspaces button*
- *#workspaces button.visible*
- *#workspaces button.focused*
- *#workspaces button.urgent*
- *#workspaces button.persistent*
- *#workspaces button.empty*
- *#workspaces button.current_output*
- *#workspaces button#sway-workspace-${name}*
- *#workspaces button.workspace-index-${index}*
- *#workspaces button.${output-class}*
