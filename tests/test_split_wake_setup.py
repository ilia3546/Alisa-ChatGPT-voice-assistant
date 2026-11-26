import json
import os
from pathlib import Path
import select
import shutil
import signal
import subprocess
import tempfile
import unittest
from unittest.mock import Mock,patch
from alisa_cli import firmware,install,runtime,state


class SplitWakeSetup(unittest.TestCase):
    def test_new_profile_defaults_and_existing_timeout_are_preserved(self):
        for model,expected in [('lite1',300),('mini1',0)]:
            config=state.defaults('native');config['host']='fixture'
            firmware.apply_model(config,model)
            self.assertEqual(config['chat_idle_seconds'],expected)
            config.update(installed=True,chat_idle_seconds=42)
            firmware.apply_model(config,model)
            self.assertEqual(config['chat_idle_seconds'],42)
            del config['chat_idle_seconds']
            firmware.apply_model(config,model)
            self.assertNotIn(b'ALISA_CHAT_IDLE_SECONDS',runtime.native_environment(config))

    def test_supported_profiles_enable_wake_without_mini1_model_spoof(self):
        for model in ('mini1','lite1','lite2'):
            config=state.defaults('native');config.update(host='fixture',model=model,chat_idle_seconds=300)
            station=Mock()
            with patch.object(runtime,'Station',return_value=station):runtime.apply_settings(config)
            writes={call.args[0]:call.args[1] for call in station.put.call_args_list}
            self.assertEqual(runtime.NATIVE+'/alisa-wake-enabled' in writes,model in ('mini1','lite1'))
            self.assertIn(b'ALISA_CHAT_IDLE_SECONDS=300',writes[runtime.NATIVE+'/runtime.env'])
            self.assertNotIn(b'ALISA_MINI1=',writes[runtime.NATIVE+'/runtime.env'])
            self.assertFalse(any('/state/' in name for name in writes))

    def test_invalid_idle_timeout_is_rejected(self):
        config=state.defaults('native');config['host']='fixture'
        for value in (-1,True,'300',2147483648):
            with self.subTest(value=value),self.assertRaises(ValueError):
                state.validate({**config,'chat_idle_seconds':value})

    def test_lite1_rejects_an_old_bundle_before_reading_station_settings(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);assets=root/'assets/native';assets.mkdir(parents=True)
            (assets/'manifest.json').write_text(json.dumps({'files':{}}))
            station=Mock()
            with patch.object(install,'ROOT',root),self.assertRaisesRegex(RuntimeError,'alisa wake'):
                install.native_files(station,'lite1')
            station.text.assert_not_called()


@unittest.skipUnless(shutil.which('bash'),'POSIX LED fixture')
class SplitWakeLedHandoff(unittest.TestCase):
    def test_usr1_restores_triggers_and_preserves_a_new_stock_frame(self):
        script=Path(__file__).resolve().parents[1]/'engines/native/station/indicator.sh'
        for stock_frame in (None,[0,77,120]*3):
            with self.subTest(stock_frame=stock_frame),tempfile.TemporaryDirectory() as folder:
                root=Path(folder);paths=[]
                for zone in range(1,4):
                    for color in ('red','green','blue'):
                        path=root/f'micro:{color}:ring{zone}';path.mkdir()
                        (path/'brightness').write_text('0\n');(path/'trigger').write_text('none [quasar]\n')
                        paths.append(path)
                env={**os.environ,'ALICE_LED_ROOT':str(root/'micro'),'ALISA_LISTEN_LED':'0',
                     'ALISA_LISTEN_LED_FILE':'','ALISA_LED_SCOPE_FILE':str(root/'absent')}
                gpio=root/'gpio';gpio.write_text('software mute\n');env['ALICE_MUTE_GPIO_STATUS']=str(gpio)
                env.pop('ALISA_MINI1',None)
                process=subprocess.Popen(['bash',str(script)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,
                                         stderr=subprocess.PIPE,text=True,env=env)
                try:
                    process.stdin.write('F 10 20 30 40 50 60 70 80 90\n');process.stdin.flush()
                    self.assertTrue(select.select([process.stdout],[],[],2)[0])
                    self.assertEqual(process.stdout.readline().strip(),'FRAME')
                    if stock_frame:
                        for path,value in zip(paths,stock_frame):(path/'brightness').write_text(str(value)+'\n')
                    process.send_signal(signal.SIGUSR1);process.wait(timeout=3)
                    self.assertEqual(process.returncode,0,process.stderr.read())
                    self.assertEqual([int((path/'brightness').read_text()) for path in paths],stock_frame or [0]*9)
                    self.assertTrue(all((path/'trigger').read_text().strip()=='quasar' for path in paths))
                finally:
                    if process.poll() is None:process.terminate();process.wait(timeout=3)
                    process.stdin.close();process.stdout.close();process.stderr.close()
