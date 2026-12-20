"""POCO M2 Pro product identity and diagnostic stages. Board data lives on devices."""
import json
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
PRODUCT = json.loads((HERE / 'product.json').read_text())
NAME = PRODUCT['codename']
HARDWARE = PRODUCT['hardware']
BENCH_CPUS = {'bench1': 1, 'bench2': 2, 'bench7': 7}
TOUCH_STAGES = ('touch', 'touch_live')
METAL_STAGE = 'darwin_metal'
DARWIN_ARGS = ('ufs=2', 'ufs_write=1', 'root_apfs=ufs_darwin', 'var_apfs=1',
               'cpus=7', 'battery=2', 'loader_return_after=360', 'hakios_watchdog=120', 'hakios_driverkit=1')
DARWIN_STAGES = ('darwin', METAL_STAGE)
DISK_STAGES = ('disk', *DARWIN_STAGES)
STORAGE_STAGES = ('first', 'storage', *DISK_STAGES)
# Each private stage has its own loader selection, never a combined GPU/radio run.
GPU_STAGES = {'gpu_tile': 1, 'gpu_fill': 2, 'gpu_flat': 3, 'gpu_color': 4}
RADIO_STAGES = {
    'radio_preflight': (1, 20), 'modem': (2, 45), 'gnss': (3, 300), 'wlan_caps': (4, 55),
    'wlan_firmware': (5, 55), 'wifi_scan': (6, 75), 'wifi_join': (7, 90), 'wifi': (8, 120),
    'wifi_gnss': (9, 300),
}
LOC_STAGES = {'gnss', 'wifi_gnss'}
LOCAL_STAGES = {*TOUCH_STAGES, *GPU_STAGES, *RADIO_STAGES, *DISK_STAGES}
STAGES = {
    **{name: ('cpus=7', 'battery=2', f'a618_draw={step}', 'loader_return_after=50') for name, step in GPU_STAGES.items()},
    **{name: ('cpus=7', 'battery=2', f'sm7125_radio={step}', f'loader_return_after={seconds}',
              *(('cpufreq=2', 'th_board=1', 'th_period_ms=100') if name in ('radio_preflight', 'wifi_gnss') else ()))
       for name, (step, seconds) in RADIO_STAGES.items()},
    'first': ('ufs=2',),
    'storage': ('ufs=2', 'cpus=7', 'battery=2', 'loader_return_after=30'),
    'disk': ('ufs=2', 'ufs_write=1', 'root_apfs=ufs_darwin', 'var_apfs=1',
             'cpus=7', 'battery=2', 'loader_return_after=45'),
    'darwin': DARWIN_ARGS,
    METAL_STAGE: (*DARWIN_ARGS, 'gpu=1', 'metal=1', 'metal_all=1', 'metal_strict=1',
                  'metal_luma_boost=1', 'fb_boot_wait_ms=2000', 'a618_dvfs=1',
                  'touchscreen=1', 'buttons=1', 'backlight=2', 'bl_level=600',
                  'cpufreq=2', 'th_board=1', 'th_period_ms=100'),
    'gauge': ('battery=1',),
    'touch': ('touchscreen=1', 'battery=2'),
    'touch_live': ('touchscreen=1', 'battery=2', 'loader_return_after=50'),
    'therm': ('battery=2', 'th_board=1'),
    'probe': ('buttons=1', 'backlight=1'),
    'light': ('backlight=2', 'bl_level=600'),
    **{name: (f'cpus={count}',) for name, count in BENCH_CPUS.items()},
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def select(stage='first'):
    require(stage in STAGES, 'unknown diagnostic stage')
    return dict(**HARDWARE, product=NAME, description=PRODUCT['title'], soc=PRODUCT['soc'], stage=stage)


def verify_mu(path):
    """Check the Mu entry selected for this SKU independently of the other models."""
    entries = re.findall(r'^!(?:if|elseif)\s+\$\(DEVICE_MODEL\)\s*==\s*(\d+)\s*\n(.*?)(?=^!)',
                         Path(path).read_text(), flags=re.M | re.S)
    selected = [entry for model, entry in entries if int(model) == HARDWARE['model']]
    require(len(selected) == 1, 'missing or ambiguous Mu model')
    for field, expected in [('Model', HARDWARE['name']), ('RetailModel', NAME), ('RetailSku', HARDWARE['sku'])]:
        names = re.findall(r'PcdSmbiosSystem' + field + r'\s*\|\s*"([^"]+)"', selected[0])
        require(names == [expected], f'wrong Mu {field}')


def verify_identity(profile, *, msm_id, board_id, product, panel, sku):
    """Check the non-secret fields of the phone before a run."""
    require(list(msm_id) == profile['msm_id'], 'SoC mismatch')
    require(list(board_id) == [int(profile['board_id'], 0), profile['revision']], 'overlay ID or revision mismatch')
    require(product == profile['product'], 'fastboot product or hardware name mismatch')
    require(panel == profile['active'], 'active panel mismatch')
    require(sku == profile['sku'], 'retail SKU mismatch')
