#!/bin/sh

# Hot-reload server in place without terminating panes, scrollback or clients.

PATH=/bin:/usr/bin
TERM=screen-256color
export PATH TERM
[ -z "$TEST_TMUX" ] && TEST_TMUX=$(readlink -f ../tmux)
command -v python3 >/dev/null || exit 101

python3 -B - "$TEST_TMUX" <<'PY'
import base64
import os
import pty
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time

TMUX = sys.argv[1]


def run(sock, *args, check=True, env=None):
    cmd = [TMUX, '-S', sock] + list(args)
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, env=env)
    if check and p.returncode != 0:
        raise AssertionError(
            f'cmd {cmd!r} failed ({p.returncode}): {p.stderr!r}')
    return p


def wait_for(fn, timeout=5.0, interval=0.05, msg='condition timed out'):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline:
        try:
            val = fn()
            if val:
                return val
        except Exception as e:
            last = e
        time.sleep(interval)
    raise AssertionError(f'{msg} (last={last!r})')


def drain_fd(fd, duration=0.1):
    end = time.monotonic() + duration
    out = bytearray()
    while time.monotonic() < end:
        r, _, _ = select.select([fd], [], [], 0.02)
        if not r:
            continue
        try:
            chunk = os.read(fd, 4096)
            if not chunk:
                break
            out.extend(chunk)
        except OSError:
            break
    return bytes(out)


tmpdir = tempfile.mkdtemp(prefix='tmux-reload-test-')
sock = os.path.join(tmpdir, 'sock')
conf = os.path.join(tmpdir, 'tmux.conf')
tmux_v1 = os.path.join(tmpdir, 'tmux-live')
tmux_v2 = os.path.join(tmpdir, 'tmux-v2')
bad_bin = os.path.join(tmpdir, 'bad-tmux')
client_proc = None
client_master = None
client2_proc = None
client2_master = None
cc_proc = None

try:
    shutil.copy2(TMUX, tmux_v1)
    shutil.copy2(TMUX, tmux_v2)
    with open(bad_bin, 'w') as f:
        f.write('#!/bin/sh\necho "simulated crash" >&2\nexit 42\n')
    os.chmod(bad_bin, 0o755)

    with open(conf, 'w') as f:
        f.write('set -g @from_conf v1\n')
        f.write('bind-key F9 display-message "old-binding"\n')

    # Start server from tmux_v1 with custom config and persistent Python shell.
    env = dict(os.environ)
    env.pop('TMUX', None)
    subprocess.run(
        [tmux_v1, '-S', sock, '-f', conf, 'new-session', '-d', '-s', 'main',
         '-x', '80', '-y', '24',
         'python3 -u -c '
         '"import sys, os; '
         'print(\'READY\', os.getpid(), flush=True); '
         '[print(\'ECHO:\' + line.strip(), flush=True) for line in sys.stdin]"'],
        check=True, env=env)

    # Wait for python process in pane 0 to print READY.
    wait_for(lambda: 'READY' in run(sock, 'capture-pane', '-p', '-t', 'main:0.0').stdout,
             msg='initial pane did not become ready')

    # Pane 1: emit 120 scrollback lines including UTF-8 & color, plus OSC 7501
    # root + child program status records, then wait for a clear trigger.
    b64 = lambda s: base64.b64encode(s.encode()).decode()
    pane1_code = (
        'import sys\n'
        'for i in range(120):\n'
        '    print(f"HIST-{i:03d}-日本語-\\033[31mRED\\033[0m", flush=True)\n'
        f'sys.stdout.write("\\033]7501;state=idle:app=demo:title={b64("Root Title")}:msg={b64("Ready")}\\033\\\\")\n'
        f'sys.stdout.write("\\033]7501;state=blocked:id=sub/1:kind=permission:progress=42:title={b64("Need OK")}:msg={b64("Approve edit")}\\033\\\\")\n'
        'print("SCROLL_DONE", flush=True)\n'
        'sys.stdin.readline()\n'
        'sys.stdout.write("\\033]7501;state=clear:id=sub/1\\033\\\\")\n'
        'print("PS_CLEARED", flush=True)\n'
        'sys.stdin.read()\n'
    )
    run(sock, 'split-window', '-t', 'main:0', '-h', 'python3', '-u', '-c', pane1_code)
    wait_for(lambda: 'SCROLL_DONE' in run(sock, 'capture-pane', '-p', '-t', 'main:0.1').stdout,
             msg='scrollback pane did not finish')

    # Window 1: alt-screen pane with distinct main buffer + alt buffer.
    run(sock, 'new-window', '-t', 'main', '-n', 'altwin',
        'python3 -u -c '
        '"import sys; '
        'sys.stdout.write(\'MAIN_BUFFER_LINE\\n\\033[?1049hALT_BUFFER_LINE\\n\'); '
        'sys.stdout.flush(); '
        'line = sys.stdin.readline(); '
        'sys.stdout.write(\'\\033[?1049lAFTER_ALT:\' + line); '
        'sys.stdout.flush(); '
        'sys.stdin.read()"')
    wait_for(lambda: 'ALT_BUFFER_LINE' in run(sock, 'capture-pane', '-p', '-t', 'main:altwin').stdout,
             msg='alt-screen pane did not enter alt screen')

    # Zoom window 0 (after selecting pane 0) and create a second session with a floating pane.
    run(sock, 'select-window', '-t', 'main:0')
    run(sock, 'select-pane', '-t', 'main:0.0')
    run(sock, 'resize-pane', '-Z', '-t', 'main:0.0')
    run(sock, 'new-session', '-d', '-s', 'other', '-x', '80', '-y', '24', 'sleep 300')
    float_pane = run(sock, 'new-pane', '-t', 'other:0', '-d', '-P', '-F', '#{pane_id}', 'sleep 300').stdout.strip()
    assert run(sock, 'display-message', '-p', '-t', float_pane, '#{pane_floating_flag}').stdout.strip() == '1'

    # Runtime options, env, paste buffers, and verify OSC 7501 program status.
    run(sock, 'set-option', '-g', '@runtime_global', 'keep-global')
    run(sock, 'set-option', '-t', 'main', '@sess_opt', 'keep-sess')
    run(sock, 'set-option', '-w', '-t', 'main:0', '@win_opt', 'keep-win')
    run(sock, 'set-option', '-p', '-t', 'main:0.0', '@pane_opt', 'keep-pane')
    run(sock, 'set-environment', '-t', 'main', 'RELOAD_ENV', 'hello-env')
    run(sock, 'set-buffer', '-b', 'mybuf', 'paste-payload-123')
    ps_fmt = '#{G:#{?program_id,#{program_id},.}=#{program_state}/#{program_name}/#{program_kind}/#{program_progress}/#{program_title}/#{program_message}|}'
    ps_before = run(sock, 'display-message', '-p', '-t', 'main:0.1', ps_fmt).stdout.strip()
    assert ps_before == '.=idle/demo///Root Title/Ready|sub/1=blocked/demo/permission/42/Need OK/Approve edit|', ps_before

    # Attach two real PTY clients (main and other), then enable destroy-unattached on main.
    client_master, client_slave = pty.openpty()
    client_proc = subprocess.Popen(
        [tmux_v1, '-S', sock, 'attach-session', '-t', 'main'],
        stdin=client_slave, stdout=client_slave, stderr=client_slave,
        env=env, close_fds=True)
    os.close(client_slave)
    client2_master, client2_slave = pty.openpty()
    client2_proc = subprocess.Popen(
        [tmux_v1, '-S', sock, 'attach-session', '-t', 'other'],
        stdin=client2_slave, stdout=client2_slave, stderr=client2_slave,
        env=env, close_fds=True)
    os.close(client2_slave)
    wait_for(lambda: set(run(sock, 'list-clients', '-F', '#{session_name}').stdout.split()) == {'main', 'other'},
             msg='attached clients did not register')
    run(sock, 'set-option', '-t', 'main', 'destroy-unattached', 'on')
    drain_fd(client_master, 0.1)
    drain_fd(client2_master, 0.1)

    # Also attach a control-mode (-C) client and verify it detaches cleanly
    # instead of being re-exec'd without its flags/handshake.
    cc_proc = subprocess.Popen(
        [tmux_v1, '-S', sock, '-C', 'attach-session', '-t', 'main',
         '-f', 'ignore-size,no-output'],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, text=True)
    wait_for(lambda: len(run(sock, 'list-clients', '-F', '#{session_name}').stdout.split()) == 3,
             msg='control-mode client did not register')

    # Record pre-reload state.
    srv_pid_before = run(sock, 'display-message', '-p', '#{pid}').stdout.strip()
    pane0_pid_before = run(sock, 'display-message', '-p', '-t', 'main:0.0', '#{pane_pid}').stdout.strip()
    pane0_id_before = run(sock, 'display-message', '-p', '-t', 'main:0.0', '#{pane_id}').stdout.strip()
    pane1_id_before = run(sock, 'display-message', '-p', '-t', 'main:0.1', '#{pane_id}').stdout.strip()
    win0_id_before = run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_id}').stdout.strip()
    zoom_before = run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_zoomed_flag}').stdout.strip()
    assert zoom_before == '1', f'expected zoomed before reload, got {zoom_before!r}'

    # 1. Pre-flight failure test: bad binary must fail cleanly without hurting server.
    p = run(sock, 'reload-server', bad_bin, check=False)
    assert p.returncode != 0, 'reload-server with bad binary unexpectedly succeeded'
    assert 'simulated crash' in p.stderr, f'missing pre-flight stderr: {p.stderr!r}'
    p2 = run(sock, 'reload-server', '/nonexistent/tmux-bin', check=False)
    assert p2.returncode != 0, 'reload-server with nonexistent binary succeeded'
    assert run(sock, 'display-message', '-p', '#{pid}').stdout.strip() == srv_pid_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0.0', '#{pane_pid}').stdout.strip() == pane0_pid_before

    # Update config file before live reload to verify config re-source.
    with open(conf, 'w') as f:
        f.write('set -g @from_conf v2\n')
        f.write('bind-key F9 display-message "new-binding"\n')

    # 2. Perform live hot-reload into tmux_v2!
    r = run(sock, 'reload-server', tmux_v2)
    assert r.returncode == 0

    # Wait until the server is running tmux_v2 (same PID, new /proc/<pid>/exe!).
    def server_is_v2():
        exe = os.readlink(f'/proc/{srv_pid_before}/exe')
        return os.path.realpath(exe) == os.path.realpath(tmux_v2)

    wait_for(server_is_v2, timeout=5.0, msg='server did not exec tmux_v2')

    # Wait for both attached clients to automatically re-exec and reattach.
    def clients_reattached_v2():
        if client_proc.poll() is not None:
            raise AssertionError(f'attached client 1 exited ({client_proc.returncode})')
        if client2_proc.poll() is not None:
            raise AssertionError(f'attached client 2 exited ({client2_proc.returncode})')
        drain_fd(client_master, 0.02)
        drain_fd(client2_master, 0.02)
        c_set = set(run(sock, 'list-clients', '-F', '#{session_name}').stdout.split())
        if c_set != {'main', 'other'}:
            return False
        cexe1 = os.readlink(f'/proc/{client_proc.pid}/exe')
        cexe2 = os.readlink(f'/proc/{client2_proc.pid}/exe')
        return (os.path.realpath(cexe1) == os.path.realpath(tmux_v2) and
                os.path.realpath(cexe2) == os.path.realpath(tmux_v2))

    wait_for(clients_reattached_v2, timeout=5.0,
             msg='attached clients did not auto-reattach on tmux_v2')

    # Control-mode (-CC) client must have exited cleanly on detach.
    cc_out, _ = cc_proc.communicate(timeout=5)
    assert cc_proc.returncode == 0, f'control-mode client exit={cc_proc.returncode}'
    assert '%exit' in cc_out, f'control-mode client missing %exit: {cc_out!r}'

    # Verify floating pane survived with floating flag intact.
    assert run(sock, 'display-message', '-p', '-t', float_pane, '#{pane_floating_flag}').stdout.strip() == '1'

    # Verify PIDs, IDs, zoom, options, env, config re-source, paste buffer.
    assert run(sock, 'display-message', '-p', '#{pid}').stdout.strip() == srv_pid_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0.0', '#{pane_pid}').stdout.strip() == pane0_pid_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0.0', '#{pane_id}').stdout.strip() == pane0_id_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0.1', '#{pane_id}').stdout.strip() == pane1_id_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_id}').stdout.strip() == win0_id_before
    assert run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_zoomed_flag}').stdout.strip() == '1'

    # Unzoom window 0 to verify saved_layout_root restored cleanly.
    run(sock, 'resize-pane', '-Z', '-t', 'main:0.0')
    assert run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_zoomed_flag}').stdout.strip() == '0'
    assert run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_panes}').stdout.strip() == '2'

    # Verify live pane process accepts input both via send-keys AND directly via reattached client PTY!
    run(sock, 'send-keys', '-t', 'main:0.0', 'PING_AFTER_RELOAD', 'Enter')
    wait_for(lambda: 'ECHO:PING_AFTER_RELOAD' in run(sock, 'capture-pane', '-p', '-t', 'main:0.0').stdout,
             msg='live pane process did not receive send-keys after reload')
    os.write(client_master, b'TYPED_VIA_CLIENT\r')
    wait_for(lambda: 'ECHO:TYPED_VIA_CLIENT' in run(sock, 'capture-pane', '-p', '-t', 'main:0.0').stdout,
             msg='reattached client PTY input did not reach pane after reload')

    # Verify full scrollback + UTF-8 preserved in pane 1!
    scroll_cap = run(sock, 'capture-pane', '-p', '-S', '-', '-t', 'main:0.1').stdout
    assert 'HIST-000-日本語-RED' in scroll_cap, 'earliest scrollback line lost'
    assert 'HIST-119-日本語-RED' in scroll_cap, 'latest scrollback line lost'
    assert 'SCROLL_DONE' in scroll_cap, 'visible screen lost'

    # Verify alt-screen + saved_grid preserved in window 1!
    assert run(sock, 'display-message', '-p', '-t', 'main:altwin', '#{alternate_on}').stdout.strip() == '1'
    assert 'ALT_BUFFER_LINE' in run(sock, 'capture-pane', '-p', '-t', 'main:altwin').stdout
    run(sock, 'send-keys', '-t', 'main:altwin', 'EXIT_ALT', 'Enter')
    wait_for(lambda: 'AFTER_ALT:EXIT_ALT' in run(sock, 'capture-pane', '-p', '-t', 'main:altwin').stdout,
             msg='alt-screen exit did not restore main buffer')
    main_buf = run(sock, 'capture-pane', '-p', '-t', 'main:altwin').stdout
    assert 'MAIN_BUFFER_LINE' in main_buf, f'saved_grid main buffer lost: {main_buf!r}'

    # Verify config re-source + runtime options + env + paste buffer + OSC 7501 status.
    assert run(sock, 'show-option', '-gqv', '@from_conf').stdout.strip() == 'v2'
    assert run(sock, 'show-option', '-gqv', '@runtime_global').stdout.strip() == 'keep-global'
    assert run(sock, 'show-option', '-t', 'main', '-qv', '@sess_opt').stdout.strip() == 'keep-sess'
    assert run(sock, 'show-option', '-w', '-t', 'main:0', '-qv', '@win_opt').stdout.strip() == 'keep-win'
    assert run(sock, 'show-option', '-p', '-t', 'main:0.0', '-qv', '@pane_opt').stdout.strip() == 'keep-pane'
    assert 'RELOAD_ENV=hello-env' in run(sock, 'show-environment', '-t', 'main', 'RELOAD_ENV').stdout
    assert run(sock, 'show-buffer', '-b', 'mybuf').stdout == 'paste-payload-123'
    assert 'new-binding' in run(sock, 'list-keys', '-T', 'prefix', 'F9').stdout
    ps_after = run(sock, 'display-message', '-p', '-t', 'main:0.1', ps_fmt).stdout.strip()
    assert ps_after == ps_before, f'program_status lost across reload: {ps_after!r} != {ps_before!r}'
    assert run(sock, 'display-message', '-p', '-t', 'main:0.1', '#{pane_program_count}').stdout.strip() == '2'
    assert run(sock, 'display-message', '-p', '-t', 'main:0.1', '#{pane_program_state}').stdout.strip() == 'blocked'

    # Verify new pane creation gets a fresh non-colliding ID and exiting a
    # pre-reload pane is reaped properly via waitpid!
    new_pid = run(sock, 'split-window', '-t', 'other', '-P', '-F', '#{pane_id}', 'sleep 300').stdout.strip()
    assert new_pid not in (pane0_id_before, pane1_id_before), f'ID collision: {new_pid}'
    run(sock, 'send-keys', '-t', 'main:0.0', 'C-d')
    wait_for(lambda: run(sock, 'display-message', '-p', '-t', 'main:0', '#{window_panes}').stdout.strip() == '1',
             msg='pre-reload pane was not reaped on exit')

    # Replace tmux_v2 in place (new inode, like `make install`) and run
    # no-arg `reload-server` to verify Linux "(deleted)" exe handling!
    old_ino = os.stat(tmux_v2).st_ino
    tmp_bin = os.path.join(tmpdir, 'tmux-v3-tmp')
    shutil.copy2(TMUX, tmp_bin)
    os.replace(tmp_bin, tmux_v2)
    new_ino = os.stat(tmux_v2).st_ino
    assert new_ino != old_ino
    # Current running exe now has " (deleted)" suffix until reload.
    run(sock, 'reload-server')
    wait_for(lambda: os.stat(f'/proc/{srv_pid_before}/exe').st_ino == new_ino,
             timeout=5.0, msg='in-place binary replacement reload did not switch inode')
    def clients_alive_after_inplace():
        drain_fd(client_master, 0.02)
        drain_fd(client2_master, 0.02)
        if client_proc.poll() is not None:
            raise AssertionError(f'client 1 exited ({client_proc.returncode})')
        if client2_proc.poll() is not None:
            raise AssertionError(f'client 2 exited ({client2_proc.returncode})')
        return set(run(sock, 'list-clients', '-F', '#{session_name}').stdout.split()) == {'main', 'other'}

    wait_for(clients_alive_after_inplace, timeout=5.0,
             msg='clients did not survive in-place reload')
    ps_after2 = run(sock, 'display-message', '-p', '-t', pane1_id_before, ps_fmt).stdout.strip()
    assert ps_after2 == ps_before, f'program_status lost across 2nd reload: {ps_after2!r}'
    run(sock, 'send-keys', '-t', pane1_id_before, 'clear', 'Enter')
    wait_for(lambda: 'PS_CLEARED' in run(sock, 'capture-pane', '-p', '-t', pane1_id_before).stdout,
             msg='pane 1 did not emit post-reload OSC 7501 clear')
    assert run(sock, 'display-message', '-p', '-t', pane1_id_before, '#{pane_program_count}').stdout.strip() == '1'
    assert run(sock, 'display-message', '-p', '-t', pane1_id_before, '#{pane_program_state}').stdout.strip() == 'idle'

finally:
    for cp in (client_proc, client2_proc, cc_proc):
        if cp is not None and cp.poll() is None:
            cp.terminate()
            try:
                cp.wait(timeout=2)
            except subprocess.TimeoutExpired:
                cp.kill()
    for mfd in (client_master, client2_master):
        if mfd is not None:
            os.close(mfd)
    subprocess.run([TMUX, '-S', sock, 'kill-server'],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    shutil.rmtree(tmpdir, ignore_errors=True)
PY
