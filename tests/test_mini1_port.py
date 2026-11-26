import hashlib
import json
import unittest
import tempfile
import shutil
import subprocess
from pathlib import Path
from unittest.mock import Mock,patch
from alisa_cli import firmware,install,runtime,state,storage
from engines.native.tools import deploy


class Mini1Port(unittest.TestCase):
    def package(self, root):
        files = {'bin/alisa-standalone': b'client', 'bin/mini1-indicator': b'indicator',
                 'indicator.sh': b'script', 'volume-libs/libasound.so.2': b'adapter'}
        package = root/'assets/native'
        for name, data in files.items():
            path = package/name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        (package/'manifest.json').write_text(json.dumps({'model': 'mini1', 'split_wake_revision':1, 'files': {
            name: hashlib.sha256(data).hexdigest() for name, data in files.items()}}))
        tool = root/'engines/native/tools/deploy.py'
        tool.parent.mkdir(parents=True)
        shutil.copyfile(deploy.__file__, tool)
        (root/'station').mkdir()
        for name in ('vpn.sh', 'boot.sh', 'native-call.sh'):
            (root/'station'/name).write_bytes(b'fixture')

    def stock(self, command):
        if command.endswith('launch.json'):
            return json.dumps({'nodes': [{'tasks': [
                {'arg': ['--platformd'], 'envs': []}, {'arg': ['--mediad'], 'envs': []}]}]})
        if command.endswith('quasar.cfg'):
            return json.dumps({'audioclient': {'controller': {'playbackParams': {
                'OPUS_STREAM': {'gstPipeline': 'appsrc name=stream-src ! {SINK}'},
                'PCM_STREAM': {'gstPipeline': 'appsrc name=stream-src ! {SINK}'}}}}})
        raise AssertionError(command)

    def test_known_model_does_not_require_quasar_config(self):
        read_text = Mock(side_effect=AssertionError('unexpected config read'))
        report = firmware.inspect_identity('yandex,station-micro\x00amlogic, axg',
                                           ('a'*64, 'b'*64), read_text)
        self.assertEqual(report['model'], 'lite1')
        read_text.assert_not_called()

    def test_axg_without_device_type_remains_unsupported(self):
        for config in ('', '{}', '{"other":"value"}', 'not JSON', '[]',
                       '{"nested":{"deviceType":"yandexmini"}}'):
            with self.subTest(config=config):
                report = firmware.inspect_identity('amlogic,axg', ('a'*64, 'b'*64),
                                                   Mock(return_value=config))
                self.assertIsNone(report['model'])

    def test_cli_payload_carries_preflight_model_without_runtime_settings(self):
        cases = [('amlogic,axg', '{"deviceType":"yandexm\\u0069ni"}', 'mini1'),
                 ('yandex,station-micro\x00amlogic,axg',
                  '{"nested":{"deviceType":"yandexmini"}}', 'lite1')]
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            self.package(root)
            station = Mock()
            station.text.side_effect = self.stock
            for device_tree, settings, model in cases:
                with self.subTest(model=model), patch.object(install, 'ROOT', root):
                    report = firmware.inspect_identity(device_tree, ('a'*64, 'b'*64),
                                                       Mock(return_value=settings))
                    files = install.native_files(station, report['model'])
                    self.assertEqual(files[runtime.NATIVE+'/station-model'], (model+'\n').encode())
                    self.assertNotIn(runtime.NATIVE+'/runtime.env', files)
                    self.assertIn(runtime.NATIVE+'/station-model', install.native_paths())

    def test_cli_rollback_restores_or_removes_model_marker(self):
        marker = runtime.NATIVE+'/station-model'
        for previous in (None, b'lite1\n'):
            with self.subTest(previous=previous), tempfile.TemporaryDirectory() as folder:
                config = state.defaults('native')
                config.update(host='fixture', model='mini1', disable_stun=True)
                config['vpn']['enabled'] = True
                station = Mock()
                station.run.return_value = subprocess.CompletedProcess([], 1 if previous is None else 0,
                                                                       previous or b'')
                station.text.return_value = '{"audio_pipeline_revision":0}'
                with patch.object(install, 'HOME', Path(folder)), \
                     patch.object(install, 'require', return_value={'model':'mini1'}), \
                     patch.object(install, 'Station', return_value=station), \
                     patch.object(runtime, 'Station', return_value=station), \
                     patch.object(install, 'native_files', return_value={marker:b'mini1\n'}), \
                     patch.object(storage, 'report', return_value={'enough':True}), \
                     patch.object(storage, 'remote_sizes', return_value={}), \
                     patch.object(install, 'status', return_value={}), \
                     self.assertRaisesRegex(RuntimeError, 'Версия клиента'):
                    install.install(config, activate=False)
                station.put.assert_any_call(marker, b'mini1\n', 0o600)
                station.put.assert_any_call(runtime.NATIVE+'/runtime.env', runtime.native_environment(config))
                self.assertTrue(config['vpn']['enabled'])
                self.assertTrue(config['disable_stun'])
                if previous is None:
                    station.run.assert_any_call('rm -f '+marker, check=False)
                else:
                    station.put.assert_any_call(marker, previous, 0o600)

    def test_direct_deploy_writes_model_marker_without_runtime_settings(self):
        uploads = {}
        def ssh(host, command, data=None):
            if command.startswith('cat '):
                return b'{}'
            if data is not None:
                destination = command.split('cat > ', 1)[1].split('.new', 1)[0]
                uploads[destination] = data
                return b''
            if command.startswith('sha256sum '):
                return hashlib.sha256(uploads[command.split(' ',1)[1]]).hexdigest().encode()
            return b''
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)/'engines/native'
            root.mkdir(parents=True)
            with patch.object(deploy, 'ROOT', root), \
                 patch.object(deploy, 'check_firmware', return_value={'model':'mini1'}), \
                 patch.object(deploy, 'mini1_payload', return_value={'bin/alisa-standalone':b'client'}), \
                 patch.object(deploy, 'profiles', side_effect=lambda launch,quasar,model:(launch,quasar)), \
                 patch.object(Path, 'read_bytes', return_value=b'fixture'), \
                 patch.object(deploy, 'ssh', side_effect=ssh), \
                 patch('sys.argv', ['deploy.py','--host','station']):
                deploy.main()
            self.assertEqual(uploads[deploy.BASE+'/station-model'], b'mini1\n')
            self.assertNotIn(deploy.BASE+'/runtime.env', uploads)
            hashes = json.loads((root/'build/deployed-files.json').read_text())
            self.assertEqual(hashes['station-model'], hashlib.sha256(b'mini1\n').hexdigest())

    def test_direct_deploy_detects_mini1_with_compact_json(self):
        def ssh(host, command):
            if 'compatible' in command:
                return b'amlogic,axg\x00'
            if command.startswith('sha256sum '):
                return b'a'*64 + b'  file\n'
            if 'quasar.cfg' in command:
                return b'{"other":"value","deviceType":"yandexmini"}'
            if command == 'uname -m':
                return b'aarch64\n'
            raise AssertionError(command)
        with patch.object(deploy, 'ssh', side_effect=ssh):
            self.assertEqual(deploy.check_firmware('station')['model'], 'mini1')

    def test_direct_deploy_checks_bundle_before_any_station_writes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            ssh = Mock()
            with patch.object(deploy, 'ROOT', root/'engines/native'), \
                 patch.object(deploy, 'ssh', ssh), \
                 patch.object(deploy, 'check_firmware', return_value={'model':'mini1'}), \
                 patch('sys.argv', ['deploy.py', '--host', 'station']), \
                 self.assertRaisesRegex(RuntimeError, 'glibc 2.23'):
                deploy.main()
            ssh.assert_not_called()

    def test_direct_deploy_requires_matching_client_and_adapter(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            package = root/'assets/native'
            files = {'bin/alisa-standalone': b'client', 'bin/mini1-indicator': b'indicator',
                     'indicator.sh': b'script', 'volume-libs/libasound.so.2': b'adapter'}
            for name, data in files.items():
                path = package/name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
            manifest = {'model': 'mini1', 'files': {
                name: hashlib.sha256(data).hexdigest() for name, data in files.items()}}
            (package/'manifest.json').write_text(json.dumps(manifest))
            binary = package/'bin/alisa-standalone'
            with patch.object(deploy, 'ROOT', root/'engines/native'):
                self.assertEqual(deploy.mini1_payload(binary), files)
                (package/'volume-libs/libasound.so.2').write_bytes(b'mismatched')
                with self.assertRaisesRegex(RuntimeError, 'matching volume adapter'):
                    deploy.mini1_payload(binary)

    def test_mini1_supports_lighting_during_replies(self):
        config={}
        firmware.apply_model(config,'mini1')
        self.assertEqual(config['model'],'mini1')
        self.assertTrue(firmware.supports_lighting('mini1'))
        self.assertFalse(firmware.supports_pause_lighting('mini1'))
        self.assertTrue(firmware.supports_lighting('yandexmidi'))

    def test_original_bundle_cannot_silently_install_mini1(self):
        station=Mock()
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder)
            assets=root/'assets/native'
            assets.mkdir(parents=True)
            (assets/'manifest.json').write_text('{"files":{}}')
            with patch.object(install,'ROOT',root),self.assertRaisesRegex(RuntimeError,'glibc 2.23'):
                install.native_files(station,'mini1')
        station.text.assert_not_called()


if __name__=='__main__':unittest.main()
