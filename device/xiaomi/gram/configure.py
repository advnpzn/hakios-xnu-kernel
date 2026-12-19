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
STAGES = {
    'first': (),
    'gauge': ('battery=1',),
    'touch': ('touchscreen=1', 'battery=2'),
    'touch_live': ('touchscreen=1', 'battery=2', 'loader_return_after=50'),
    'therm': ('battery=2',),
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
