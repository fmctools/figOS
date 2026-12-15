#!/bin/zsh
# Builds figOS Home (the HomeKit bridge) and puts it in ~/Applications. HomeKit needs an app signed with its
# entitlement: this builds the iOS app and runs it on this Mac ("Designed for iPad", Apple silicon), which a
# personal team can provision (its Mac Catalyst profile can't carry HomeKit). Automatic signing, team in project.yml.
#   ./build.sh            build, install to ~/Applications/figOS Home.app
#   ./build.sh --open     and open it
set -e
cd "$(dirname "$0")"
export DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
command -v xcodegen >/dev/null || { echo "xcodegen is needed: brew install xcodegen"; exit 1; }
[ -n "${FIGOS_DEV_TEAM:-}" ] || { echo "set FIGOS_DEV_TEAM to your Apple team ID (Xcode › Settings › Accounts)"; exit 1; }
xcodegen generate -q
MAC_ID=$(system_profiler SPHardwareDataType 2>/dev/null | awk '/Provisioning UDID/{print $3}')   # this Mac, as a device
xcodebuild -project figOSHome.xcodeproj -scheme figOSHome -configuration Release -destination "id=$MAC_ID" \
  -derivedDataPath build/dd -allowProvisioningUpdates build -quiet
APP="build/dd/Build/Products/Release-iphoneos/figOS Home.app"
mkdir -p ~/Applications
pgrep -f "/figOS Home.app/figOS Home$" >/dev/null && { pkill -f "/figOS Home.app/figOS Home$"; sleep 1; } || true   # only figOS Home itself
rm -rf ~/Applications/"figOS Home.app"
# an iPad app on the Mac runs from a wrapper: Wrapper/<the iOS bundle> and a WrappedBundle link to it
mkdir -p ~/Applications/"figOS Home.app/Wrapper"
ditto "$APP" ~/Applications/"figOS Home.app/Wrapper/figOS Home.app"
ln -s "Wrapper/figOS Home.app" ~/Applications/"figOS Home.app/WrappedBundle"
echo "built ~/Applications/figOS Home.app ($(codesign -dv ~/Applications/"figOS Home.app/Wrapper/figOS Home.app" 2>&1 | awk -F= '/TeamIdentifier/{print "team " $2}'))"
[ "$1" = "--open" ] && open ~/Applications/"figOS Home.app" || true
