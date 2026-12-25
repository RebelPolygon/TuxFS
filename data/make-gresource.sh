#!/bin/sh
# Lists the files that become part of the program, for glib-compile-resources.
cd "$(dirname "$0")" || exit 1
echo '<?xml version="1.0" encoding="UTF-8"?>'
echo '<gresources><gresource prefix="/org/tuxfs/TuxFS">'
echo '<file compressed="true">style.css</file>'
for f in icons/*x*/*.png; do
    d=${f%/*}
    echo "<file alias=\"$d/actions/${f##*/}\">$f</file>"
done
echo '<file alias="icons/128x128/apps/org.tuxfs.TuxFS.png">org.tuxfs.TuxFS.png</file>'
echo '</gresource></gresources>'
