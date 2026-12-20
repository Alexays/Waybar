waybar-temperature(5)

# NAME

waybar - temperature module

# DESCRIPTION

The *temperature* module displays the current temperature, fan, and power from sensors in hwmon or thermal zone.

# CONFIGURATION

Addressed by *temperature*

*thermal-zone*: ++
	typeof: integer ++
	The thermal zone, as in */sys/class/thermal/*.

*hwmon-path*: ++
	typeof: string ++
	The sensor path to use, e.g. */sys/class/hwmon/hwmon2/temp1_input* instead of one in */sys/class/thermal/*.
	This can also be an array of strings. In this case, waybar will check each item in the array and use the first valid one.
	This is suitable if you want to share the same configuration file among different machines with different hardware configurations.

*hwmon-path-abs*: ++
	typeof: string ++
	The path of the hwmon-directory of the device, e.g. */sys/devices/pci0000:00/0000:00:18.3/hwmon*. (Note that the subdirectory *hwmon/hwmon#*, where *#* is a number is not part of the path!) Has to be used together with *input-filename*.
	This can also be an array of strings, for which, it just works like *hwmon-path*.

*hwmon-name*: ++
	typeof: string ++
	Select a hwmon device by its name (from /sys/class/hwmon/\*/name), e.g. *amdgpu*.
	Requires *input-filename* to be set.
	Cannot be used together with *hwmon-path* or *hwmon-path-abs*.

*input-filename*: ++
	typeof: string ++
	The sensor filename of your *hwmon-path-abs* (also used by *hwmon-by-name*), e.g. *temp1_input*

*hwmon-by-name*: ++
	typeof: string ++
	The substring to search for in */sys/class/hwmon/hwmonX/name* (where hwmonX is any folder in */sys/class/hwmon/*).
	Waybar will search for every directory in */sys/class/hwmon/* and uses the directory in which the *name* matches *hwmon-by-name*.

*warning-threshold*: ++
	typeof: integer ++
	The threshold before it is considered warning (Celsius).

*critical-threshold*: ++
	typeof: integer ++
	The threshold before it is considered critical (Celsius).

*interval*: ++
	typeof: integer or float ++
	default: 10 ++
	The interval in which the information gets polled.

*disable-on-sleep*: ++
	typeof: bool ++
	default: false ++
	Pause polling while the bar is unmapped from its output, e.g. when the output is disabled or disconnected, and resume once the bar is mapped again.
	Turning an output off with DPMS does not necessarily unmap the bar: on Hyprland, for example, the bar stays mapped and polling continues while the display is powered off.

*type*: ++
	typeof: string ++
	default: temperature ++
	Type of the sensor. Can be one of: temperature, fan, power. Indicates how readings are interpreted.

*format-warning*: ++
	typeof: string ++
	The format to use when reading is considered warning

*format-critical*: ++
	typeof: string ++
	The format to use when reading is considered critical

*format*: ++
	typeof: string  ++
	default: {temperatureC}°C ++
	The format in which the reading should be displayed. Depending on the type, accepted formats are:
	- `temperatureC` for temperature in Celcius,
	- `temperatureF` for temperature in Fahrenheit,
	- `temperatureK` for temperature in Kelvin,
	- `fan` for fan speed in RPM,
	- `power` for power draw in Watts.
	If a format specifier that is not relevant to the sensor type is used, value will be always 0. For example, if sensor type is `temperature` then `{fan}` and `{power}` format strings will always resolve to `0`.

*format-icons*: ++
	typeof: array ++
	Based on the current temperature (Celsius) and *critical-threshold* if available, the corresponding icon gets selected. The order is *low* to *high*.

*tooltip-format*: ++
	typeof: string  ++
	default: {temperatureC}°C ++
	The format for the tooltip

*rotate*: ++
	typeof: integer ++
	Positive value to rotate the text label (in 90 degree increments).

*max-length*: ++
	typeof: integer ++
	The maximum length in characters the module should display.

*min-length*: ++
	typeof: integer ++
	The minimum length in characters the module should accept.

*align*: ++
	typeof: float ++
	The alignment of the label within the module, where 0 is left-aligned and 1 is right-aligned. If the module is rotated, it will follow the flow of the text.

*justify*: ++
	typeof: string ++
	The alignment of the text within the module's label, allowing options 'left', 'right', or 'center' to define the positioning.

*on-click*: ++
	typeof: string ++
	Command to execute when you click on the module.

*on-click-middle*: ++
	typeof: string ++
	Command to execute when middle-clicked on the module using mousewheel.

*on-click-right*: ++
	typeof: string ++
	Command to execute when you right-click on the module.

*on-update*: ++
	typeof: string ++
	Command to execute when the module is updated.

*on-scroll-up*: ++
	typeof: string ++
	Command to execute when scrolling up on the module.

*on-scroll-down*: ++
	typeof: string ++
	Command to execute when scrolling down on the module.

*smooth-scrolling-threshold*: ++
	typeof: double ++
	Threshold to be used when scrolling.

*tooltip*: ++
	typeof: bool ++
	default: true ++
	Option to disable tooltip on hover.

*menu*: ++
	typeof: string ++
	Action that popups the menu.

*menu-file*: ++
	typeof: string ++
	Location of the menu descriptor file. There need to be an element of type
	GtkMenu with id *menu*

*menu-actions*: ++
	typeof: array ++
	The actions corresponding to the buttons of the menu.

*expand*: ++
	typeof: bool ++
	default: false ++
	Enables this module to consume all left over space dynamically.

# FORMAT REPLACEMENTS

*{temperatureC}*: Temperature in Celsius.

*{temperatureF}*: Temperature in Fahrenheit.

*{temperatureK}*: Temperature in Kelvin.

*{icon}*: Icon, as selected from *format-icons* based on the current temperature.

*{fan}*: Fan speed in RPM.

*{power}*: Power in Watts.

# EXAMPLES

```
 "temperature": {
	// "thermal-zone": 2,
	// "hwmon-path": ["/sys/class/hwmon/hwmon2/temp1_input", "/sys/class/thermal/thermal_zone0/temp"],
	// "critical-threshold": 80,
	// "format-critical": "{temperatureC}°C ",
	// "type": "temperature",
	"format": "{temperatureC}°C "
}
```

```
"temperature#cpufan1": {
	"hwmon-path-abs": "/sys/devices/platform/thinkpad_hwmon/hwmon",
	"input-filename": "fan1_input",
	"type": "fan",
	"critical-threshold": 5000,
	"interval": 3,
	"format": "{icon}  {fan}",
	"format-icons": [""],
},
```

```
"temperature#gpupower": {
	"hwmon-path-abs": "/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.0/0000:02:00.0/0000:03:00.0/hwmon",
	"input-filename": "power1_average",
	"type": "power",
	"critical-threshold": 375,
	"interval": 3,
	"format": "{power}W",
},
```

# STYLE

- *#temperature*
- *#temperature.warning*
- *#temperature.critical*

# TROUBLESHOOTING

## Finding your thermal zone

To list all the thermal zone types, run:

```
for i in /sys/class/thermal/thermal_zone*; do echo "$i: $(<$i/type)"; done
```

## Finding an hwmon path

If you do not have a thermal zone, use *sensors* to find the preferred
temperature source, then run:

```
for i in /sys/class/hwmon/hwmon*/temp*_input; do echo "$(<$(dirname $i)/name): $(cat ${i%_*}_label 2>/dev/null || echo $(basename ${i%_*})) $(readlink -f $i)"; done
```

to find the path to the desired file, then set it in *hwmon-path*.
