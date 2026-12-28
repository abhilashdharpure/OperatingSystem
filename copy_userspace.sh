cp src/userspace/bin/init/init image/root/bin/init
# cp src/userspace/bin/test/test image/root/bin/test
# cp src/userspace/bin/wl-test/wl-test image/root/bin/wl-test
cp src/compositor/build/luma-compositor image/root/bin/comp
# cp src/compositor/test image/root/bin/c-test
cp src/userspace/bin/init/init build/x86_64_debug/root/bin/init 
# cp src/userspace/bin/test/test build/x86_64_debug/root/bin/test
# cp src/userspace/bin/wl-test/wl-test  build/x86_64_debug/root/bin/wl-test
cp src/compositor/build/luma-compositor build/x86_64_debug/root/bin/comp
# cp src/client/build/client image/root/bin/client
# cp src/client/build/client build/x86_64_debug/root/bin/client
cp src/luma_os_gui/build/luma_os_gui.stripped image/root/bin/luma_os_gui
cp src/luma_os_gui/build/luma_os_gui.stripped build/x86_64_debug/root/bin/luma_os_gui
cp src/applications/file_manager/build/file_manager.stripped image/root/bin/file_manager
cp src/applications/file_manager/build/file_manager.stripped build/x86_64_debug/root/bin/file_manager
cp src/applications/settings/build/settings.stripped image/root/bin/settings
cp src/applications/settings/build/settings.stripped build/x86_64_debug/root/bin/settings
cp src/applications/editor/build/editor.stripped image/root/bin/editor
cp src/applications/editor/build/editor.stripped build/x86_64_debug/root/bin/editor
cp src/applications/terminal/build/terminal.stripped image/root/bin/terminal
cp src/applications/terminal/build/terminal.stripped build/x86_64_debug/root/bin/terminal
cp src/netd/build/netd.stripped image/root/bin/netd
cp src/netd/build/netd.stripped build/x86_64_debug/root/bin/netd
cp src/nettest/build/nettest.stripped image/root/bin/nettest
cp src/nettest/build/nettest.stripped build/x86_64_debug/root/bin/nettest
cp src/applications/browser/build/browser.stripped image/root/bin/browser
cp src/applications/browser/build/browser.stripped build/x86_64_debug/root/bin/browser
