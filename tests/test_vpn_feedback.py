import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest


ROOT=Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name=='posix','POSIX station shell')
class VpnFailureFeedback(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory();self.addCleanup(self.temp.cleanup)
        self.root=Path(self.temp.name);self.base=self.root/'base';self.base.mkdir()
        self.native=self.root/'native/bin';self.native.mkdir(parents=True)
        self.tools=self.root/'tools';self.tools.mkdir()
        self.pid=self.root/'alisa-vpn.pid';self.pid.write_text('12345\n')
        self.live=self.root/'live';self.live.touch()
        self.events=self.root/'events'
        self.env={**os.environ,'PATH':str(self.tools)+os.pathsep+os.environ['PATH'],
                  'FIXTURE_EVENTS':str(self.events),'FAIL_HEALTH':'0'}
        self.tool(self.tools/'flock','raise SystemExit(0)')
        self.tool(self.tools/'sleep','import time;time.sleep(.01)')
        self.tool(self.tools/'ip','raise SystemExit(0)')
        self.tool(self.native/'alisa-standalone','''
with open(os.environ['FIXTURE_EVENTS'],'a') as stream:stream.write(sys.argv[1]+'\\n')
if sys.argv[1]=='vpn-health':raise SystemExit(int(os.environ['FAIL_HEALTH']))
''')
        source=(ROOT/'station/vpn.sh').read_text()
        source=source.replace('/tmp/alisa-',str(self.root/'alisa-'))
        source=source.replace('/data/opt/alisa-cli',str(self.base))
        source=source.replace('/data/opt/alisa-standalone',str(self.root/'native'))
        owned='''owned() {
    [ -r "$PID" ] && [ -f "LIVE_FILE" ] || return 1
    read -r task_pid < "$PID"
}
'''.replace('LIVE_FILE',str(self.live))
        source=source.replace('case "${1:-}" in',owned+'case "${1:-}" in')
        self.script=self.base/'vpn.sh';self.script.write_text(source)

    def tool(self,path,body):
        path.write_text('#!'+sys.executable+'\nimport os,sys\n'+body+'\n');path.chmod(0o700)

    def launch(self):
        process=subprocess.Popen(['sh',str(self.script),'watch'],env=self.env,
                                 stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        def cleanup():
            if process.poll() is None:process.terminate()
            process.communicate(timeout=3)
        self.addCleanup(cleanup)
        return process

    def actions(self):
        return self.events.read_text().splitlines() if self.events.exists() else []

    def wait_action(self,action):
        deadline=time.monotonic()+4
        while time.monotonic()<deadline:
            if action in self.actions():return
            time.sleep(.01)
        self.fail('missing action '+action+': '+repr(self.actions()))

    def test_abnormal_core_exit_sends_fixed_failure(self):
        process=self.launch();self.wait_action('vpn-health')
        self.live.unlink();process.wait(timeout=3)
        self.assertIn('vpn-failed',self.actions())
        self.assertNotIn('close',self.actions())

    def test_failed_health_sends_failure_while_core_is_owned(self):
        self.env['FAIL_HEALTH']='1';process=self.launch()
        self.wait_action('vpn-failed')
        self.pid.unlink();process.wait(timeout=3)
        self.assertNotIn('close',self.actions())

    def test_manual_stop_removes_marker_and_closes_quietly(self):
        core=subprocess.Popen([sys.executable,'-c','import time;time.sleep(20)'])
        def cleanup():
            if core.poll() is None:core.terminate()
            core.wait(timeout=3)
        self.addCleanup(cleanup)
        self.pid.write_text(str(core.pid)+'\n')
        process=self.launch();self.wait_action('vpn-health')
        stopped=subprocess.run(['sh',str(self.script),'stop'],env=self.env,capture_output=True,timeout=3)
        self.assertEqual(stopped.returncode,0,stopped.stderr.decode())
        process.wait(timeout=3);core.wait(timeout=3)
        self.assertFalse(self.pid.exists())
        self.assertIn('close',self.actions())
        self.assertNotIn('vpn-failed',self.actions())

    def test_watcher_term_is_a_quiet_close(self):
        process=self.launch();self.wait_action('vpn-health')
        process.send_signal(signal.SIGTERM);process.wait(timeout=3)
        self.assertIn('close',self.actions())
        self.assertNotIn('vpn-failed',self.actions())
