"""Private 24B119 temperature sources, served on the RAM root only."""
import plistlib

from configure import require

PROFILE = 'N104AP-Info.plist'
# In hw.thermal.board order. A four-character lookup is also its match name.
KEYS = ('Tc0x', 'Tg2x', 'TG0B', 'TN0n', 'TQUT', 'TLCD')


def adapt(data):
    original = plistlib.loads(data)
    sensors = original['Sensors']
    require(len(sensors) == 62 and len({item['4CharCode'] for item in sensors}) == len(sensors)
            and sum(item.get('requiresWatchDog', True) for item in sensors) == 49,
            'unexpected restore thermal configuration')
    by_code = {item['4CharCode']: item for item in sensors}
    require({'TG0B', 'Tc0x', 'Tg2x', 'TN0n'} <= by_code.keys(), 'missing thermal inputs')
    # Keep the battery input first for low-temperature mitigation. The
    # TSENS sources are zone maxima. NVM, quiet and LCD are separate NTCs.
    original['Sensors'] = [
        dict(matchName=key, synthSensor=False, requiresWatchDog=True,
             filterParams=by_code.get(key, {}).get('filterParams', 0),
             **{'4CharCode': key}) for key in ('TG0B', 'TN0n', 'TQUT', 'TLCD', 'Tc0x', 'Tg2x')]
    # The panel and camera do not consume the iPhone virtual skin grid.
    cfg = original['generalProductConfig']
    for name in ('needsPushingTSFDtoDisplayDriver', 'monitorsCameraSensors',
                 'shouldDispatchVirtualTemp', 'enableSendingMaxTempToDisplayDriver'):
        require(name in cfg, 'unknown thermal profile revision')
        cfg[name] = False
    return plistlib.dumps(original, fmt=plistlib.FMT_BINARY, sort_keys=False)


def generate(source):
    directory = source / 'rootfs/System/Library/ThermalMonitor'
    path = directory / PROFILE
    require(not directory.is_symlink() and list(directory.iterdir()) == [path] and
            path.is_file() and not path.is_symlink() and 0 < path.stat().st_size < 1 << 20,
            'unexpected ThermalMonitor contents')
    return adapt(path.read_bytes())
