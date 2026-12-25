#!/bin/sh
# Lists the icons that become part of the Qt version, for Qt's "rcc".
cd "$(dirname "$0")/.." || exit 1
echo '<RCC><qresource prefix="/icons">'
for f in icons/*x*/*.png; do
    echo "<file alias=\"${f#icons/}\">$PWD/$f</file>"
done
echo "<file alias=\"app.png\">$PWD/org.tuxfs.TuxFS.png</file>"
echo '</qresource></RCC>'
