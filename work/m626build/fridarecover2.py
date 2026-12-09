import frida, sys, time

MODE = sys.argv[1]  # sign | read | kill
dev = frida.get_device_manager().add_remote_device("192.168.50.30:27043")
D = "/var/jb/Library/MobileSubstrate/DynamicLibraries/ios-mcp.dylib"

def spawn_sh(cmd, wait_s=12):
    pid = dev.spawn(["/var/jb/bin/sh", "-c", cmd], stdio="pipe")
    dev.resume(pid)
    t0 = time.time()
    while time.time() - t0 < wait_s:
        try:
            names = {p.pid for p in dev.enumerate_processes()}
        except Exception:
            names = set()
        if pid not in names:
            break
        time.sleep(0.5)
    try:
        dev.kill(pid)
    except Exception:
        pass
    return pid

def sb_pid():
    return [p for p in dev.enumerate_processes() if p.name == "SpringBoard"][0].pid

def eval_sb(code, timeout=15):
    sess = dev.attach(sb_pid())
    msgs = []
    s = sess.create_script(code)
    s.on("message", lambda m, d: msgs.append(m))
    s.load()
    t0 = time.time()
    while time.time() - t0 < timeout:
        if any(m.get("type") == "send" for m in msgs):
            break
        time.sleep(0.3)
    try:
        sess.detach()
    except Exception:
        pass
    return msgs

if MODE == "sign":
    inner = ("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; "
             "cp %s /var/mobile/ios-mcp.dylib.unsigned.bak; echo backup=$?; "
             "ldid -S %s; echo ldid=$?; ls -la %s" % (D, D, D))
    cmd = "{ " + inner + "; } > /var/mobile/rec.log 2>&1"
    print("spawn child pid", spawn_sh(cmd))
elif MODE == "read":
    code = r"""
try {
  var openf = new NativeFunction(Module.getGlobalExportByName('open'), 'int', ['pointer','int']);
  var readf = new NativeFunction(Module.getGlobalExportByName('read'), 'long', ['int','pointer','ulong']);
  var closef = new NativeFunction(Module.getGlobalExportByName('close'), 'int', ['int']);
  var fd = openf(Memory.allocUtf8String('/var/mobile/rec.log'), 0);
  if (fd < 0) { send('openfail '+fd); }
  else {
    var buf = Memory.alloc(8192);
    var n = readf(fd, buf, 8192);
    closef(fd);
    send('n='+n+' :: '+buf.readUtf8String(n > 0 ? n : 0));
  }
} catch(e) { send('readerr '+e); }
"""
    print(eval_sb(code))
elif MODE == "diag":
    inner = ("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; "
             "echo magic:; od -An -tx1 -N16 " + D + "; "
             "echo crashes:; ls -t /var/mobile/Library/Logs/CrashReporter/ 2>/dev/null | head -6; "
             "echo procs:; ps ax -o pid=,comm= 2>/dev/null | grep -iE 'mcp|springboard' | head -8; "
             "echo ldid-e:; ldid -e " + D + " 2>&1 | head -12")
    cmd = "{ " + inner + "; } > /var/mobile/rec.log 2>&1"
    print("spawn child pid", spawn_sh(cmd, wait_s=15))
elif MODE == "mods":
    code = r"""
var out = [];
Process.enumerateModules().forEach(function(m){
  if (/mcp|ellekit|substrate/i.test(m.name)) out.push(m.name+' @ '+m.base+' size='+m.size);
});
send(out.length ? out.join('\n') : 'NONE');
"""
    print(eval_sb(code))
elif MODE == "restore":
    inner = ("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; "
             "/var/jb/usr/bin/python3 -c 'import urllib.request; urllib.request.urlretrieve(\"http://192.168.50.108:8000/iosmcp-orig.dylib\", \"/var/mobile/ios-mcp-orig.dylib\")'; echo py=$?; "
             "ls -la /var/mobile/ios-mcp-orig.dylib; "
             "cp /var/mobile/ios-mcp-orig.dylib " + D + "; echo cp=$?; "
             "ls -la " + D)
    cmd = "{ " + inner + "; } > /var/mobile/rec.log 2>&1"
    print("spawn child pid", spawn_sh(cmd, wait_s=25))
elif MODE == "deb":
    inner = ("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; "
             "/var/jb/usr/bin/python3 -c 'import urllib.request; urllib.request.urlretrieve(\"http://192.168.50.108:8000/iosmcp-upstream/com.witchan.ios-mcp_1.2.8_iphoneos-arm64.deb\", \"/var/mobile/upstream.deb\")'; echo dl=$?; "
             "ls -la /var/mobile/upstream.deb; "
             "dpkg -i --force-downgrade /var/mobile/upstream.deb; echo dpkg=$?; "
             "dpkg -s com.witchan.ios-mcp 2>/dev/null | grep -E '^(Version|Status):'; "
             "ls /var/jb/Library/MobileSubstrate/DynamicLibraries/ | grep -i mcp")
    cmd = "{ " + inner + "; } > /var/mobile/rec.log 2>&1"
    print("spawn child pid", spawn_sh(cmd, wait_s=40))
elif MODE == "signfork":
    src = "/var/mobile/Library/Caches/ios-mcp-uploads/8CD51470-7947-40CC-8784-8335DD9D7D79-ios-mcp-fork-unsigned.dylib"
    inner = ("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; "
             "cp " + src + " /var/mobile/ios-mcp-fork-signed.dylib; echo cp=$?; "
             "ldid -S /var/mobile/ios-mcp-fork-signed.dylib; echo ldid=$?; "
             "ls -la /var/mobile/ios-mcp-fork-signed.dylib")
    cmd = "{ " + inner + "; } > /var/mobile/rec.log 2>&1"
    print("spawn child pid", spawn_sh(cmd, wait_s=20))
elif MODE == "kill":
    print("spawn child pid", spawn_sh("export PATH=/var/jb/usr/bin:/var/jb/bin:/usr/bin:/bin; killall SpringBoard; echo killed=$?", wait_s=6))
print("DONE", MODE)
