"""One QEMU guest with external serial and QMP observers."""
import os
import subprocess
import m0

def run(name, checks):
    m0.RUN = os.path.join(m0.BUILD, name)
    os.makedirs(m0.RUN, exist_ok=True)
    for filename in os.listdir(m0.RUN):
        os.unlink(os.path.join(m0.RUN, filename))
    com = {n: m0.Serial(n) for n in (1, 2, 3)}
    qmp = m0.Qmp(os.path.join(m0.RUN, 'qmp.sock'))
    args = ['nice', 'qemu-system-x86_64', '-machine', 'pc', '-m', '2G', '-smp', '6',
            *m0.accel_args(), '-display', 'none', '-no-reboot', '-no-shutdown',
            '-cdrom', os.path.join(m0.BUILD, 'selfos.iso'),
            '-qmp', f'unix:{qmp.path},server=on,wait=off']
    for n in com:
        args += ['-chardev', f'socket,id=com{n},path={com[n].sock_path},server=on,wait=off,logfile={com[n].path}',
                 '-serial', f'chardev:com{n}']
    with open(os.path.join(m0.RUN, 'qemu.out'), 'w') as output:
        vm = subprocess.Popen(args, stdout=output, stderr=subprocess.STDOUT)
        try:
            for port in com.values(): port.connect()
            qmp.connect()
            checks(com, qmp)
        finally:
            try: qmp.cmd('quit')
            except Exception: pass
            try: vm.wait(10)
            except subprocess.TimeoutExpired: vm.kill(); vm.wait()
