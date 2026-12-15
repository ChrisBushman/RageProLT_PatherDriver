#!/bin/sh
# Quartz Extreme on the Rage LT Pro: install / remove the CoreGraphics Configuration.plist that lets WindowServer use the accelerator
# for the desktop compositor.  usage: sudo sh rage-qe-config.sh on | off | status
# "on"  backs up the stock plist once (/Library/RageProLT/Configuration.plist.stock), then installs config/Configuration.plist.qe.
# "off" puts the stock plist back byte for byte.  Either takes effect at the next WindowServer start (log out and in, or reboot).
# Panther's md5 is BSD md5; no timeout/grep -o.
HERE=`cd \`dirname "$0"\` && pwd`
SRC="$HERE/../../config/Configuration.plist.qe"; [ -f "$SRC" ] || SRC="$HERE/Configuration.plist.qe"
R=/System/Library/Frameworks/ApplicationServices.framework/Versions/A/Frameworks/CoreGraphics.framework/Versions/A/Resources
CUR="$R/Configuration.plist"
BK=/Library/RageProLT/Configuration.plist.stock
STOCK_MD5=a0f09d063304d7acbd86f31a6dc2ec90        # Panther 10.3.9's own file
sum() { md5 "$1" | sed 's/.*= //'; }
[ -f "$CUR" ] || { echo "no $CUR: not a Panther CoreGraphics?"; exit 1; }
case "$1" in
status)
    s=`sum "$CUR"`
    if [ "$s" = "$STOCK_MD5" ]; then echo "stock Configuration.plist (Quartz Extreme off)"
    elif [ -f "$SRC" ] && [ "$s" = "`sum "$SRC"`" ]; then echo "Rage Quartz Extreme Configuration.plist installed"
    else echo "Configuration.plist is neither the stock one nor ours ($s)"; fi ;;
on)
    [ "`id -u`" = 0 ] || { echo "run as root: sudo sh $0 on"; exit 1; }
    [ -f "$SRC" ] || { echo "missing $SRC"; exit 1; }
    mkdir -p /Library/RageProLT
    if [ ! -f "$BK" ]; then
        [ "`sum "$CUR"`" = "$STOCK_MD5" ] || { echo "the installed plist is not the stock 10.3.9 file and no backup exists: refusing to overwrite it"; exit 1; }
        cp -p "$CUR" "$BK" || exit 1
    fi
    cp "$SRC" "$CUR" && chown root:wheel "$CUR" && chmod 644 "$CUR" || exit 1
    echo "installed; log out and back in (or reboot) for WindowServer to pick it up" ;;
off)
    [ "`id -u`" = 0 ] || { echo "run as root: sudo sh $0 off"; exit 1; }
    [ -f "$BK" ] || { echo "no backup $BK: nothing to restore"; exit 1; }
    cp "$BK" "$CUR" && chown root:wheel "$CUR" && chmod 644 "$CUR" || exit 1
    echo "stock plist restored; log out and back in (or reboot)" ;;
*) echo "usage: sudo sh $0 on | off | status"; exit 2 ;;
esac
