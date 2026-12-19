#!/usr/bin/env python3
"""Select one Miatoll model and display. Produce an external board package, never flash a phone."""
import argparse
import json
import os
from pathlib import Path
import re
from string import Template
import tempfile

HERE = Path(__file__).resolve().parent
DATA = json.loads((HERE / 'profiles.json').read_text())
PRODUCT = json.loads((HERE / 'product.json').read_text())
BENCH_CPUS = {'bench1': 1, 'bench2': 2, 'bench7': 7}
STAGES = ('first', 'probe', 'light', *BENCH_CPUS)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def select(model, panel, stage='first'):
    """Match the retail SKU, numeric Mu model or an unambiguous codename."""
    require(stage in STAGES, 'unknown diagnostic stage')
    require(panel in DATA['panels'], 'choose the active panel explicitly')
    matches = [row for row in DATA['models'] if str(model) in
               (str(row['model']), row['product'], row['sku'])]
    require(matches, 'unknown model, SKU or product')
    require(len(matches) == 1, 'ambiguous product, choose the Mu model number or full retail SKU')
    row = matches[0]
    display = DATA['panels'][panel]
    board = DATA['boards'][row['product']]
    # Only routes confirmed for this combination may be probed. The
    # framebuffer shared by these boards says nothing about the panel.
    route = board.get('wled', {}).get(panel)
    features = []
    bootargs = PRODUCT['bootargs'].copy()
    if stage in BENCH_CPUS:
        count = BENCH_CPUS[stage]
        require(count == 1 or count in board.get('smp', []), 'unverified secondary cores for this model')
        bootargs.append(f'cpus={count}')
    elif stage == 'light':
        require(route, 'no measured WLED route for this model and panel. Use probe first')
        features.append('backlight-wled5')
        bootargs.extend(['backlight=2', 'bl_level=600'])
    elif stage == 'probe':
        features.append('buttons-pmic')
        bootargs.append('buttons=1')
        if route:
            features.append('backlight-wled5')
            bootargs.append('backlight=1')
    return dict(**row, board_id=board['board_id'], revision=board['revision'], stage=stage,
                wled=route, restart_reason=board.get('restart_reason'), bootargs=bootargs,
                pon_channel=board.get('pon_channel'), family=DATA['family'], soc=DATA['soc'],
                msm_id=DATA['msm_id'], panel=panel, active=display['active'], node=display['node'],
                features=features, description=f"{row['name']} ({row['product']}, {display['label']})")


def verify_mu(path):
    """Use the selected Mu source as authority on model numbers and SKUs."""
    raw = Path(path).read_text()
    found = []
    for match in re.finditer(r'^!(?:if|elseif)\s+\$\(DEVICE_MODEL\)\s*==\s*(\d+)\s*\n(.*?)(?=^!)',
                             raw, flags=re.M | re.S):
        names = {}
        for field, key in [('Model', 'name'), ('RetailModel', 'product'), ('RetailSku', 'sku')]:
            value = re.findall(r'PcdSmbiosSystem' + field + r'\s*\|\s*"([^"]+)"', match[2])
            require(len(value) == 1, 'missing or ambiguous model metadata in Mu')
            names[key] = value[0]
        found.append(dict(model=int(match[1]), **names))
    require(found == DATA['models'], 'Mu model table differs from the selected device package')


def verify_identity(profile, *, msm_id, board_id, product, panel, sku=None):
    """Compare already parsed non-secret hardware fields. No fallback on unknown input."""
    require(list(msm_id) == profile['msm_id'], 'SoC mismatch')
    require(list(board_id) == [int(profile['board_id'], 0), profile['revision']], 'overlay ID or revision mismatch')
    require(product == profile['product'], 'fastboot product or hardware name mismatch')
    require(panel == profile['active'], 'active panel mismatch')
    if sku is not None:
        require(sku == profile['sku'], 'retail SKU mismatch')
    elif sum(row['product'] == product for row in DATA['models']) > 1:
        raise ValueError('ambiguous product needs a verified retail SKU')


def render(profile):
    values = {k: profile[k] for k in ('family', 'soc', 'product', 'description')}
    values['features'] = ', '.join(f'"{feature}"' for feature in profile['features']) or '<>'
    values['framebuffer'] = PRODUCT['framebuffer']
    values['cpus'] = BENCH_CPUS.get(profile['stage'], 1)
    address = profile['restart_reason']
    values['restart'] = f'\n\t\tqcom-restart-reason = <{address}>;' if address else ''
    if profile['pon_channel'] is not None:
        values['restart'] += f'\n\t\tqcom-pon-gen2-channel = <{profile["pon_channel"]}>;'
    values['header_version'] = PRODUCT['boot']['header_version']
    values['bootargs'] = ', '.join(json.dumps(a) for a in profile['bootargs'])
    values['backlight'] = 'type = "soft";'
    if profile['wled']:
        fields = ['type = "pm6150l-wled";']
        fields.extend(f'wled-{key} = <{value}>;' for key, value in profile['wled'].items())
        values['backlight'] = '\n\t\t'.join(fields)
    return Template((HERE / 'board.dts.in').read_text()).substitute(values)


def package(profile, out):
    """Return the one package directory. Never replace another selection or its edits."""
    parent = Path(out).resolve()
    parent.mkdir(parents=True, exist_ok=True)
    dest = parent / profile['family']
    text = render(profile)
    limits = ('The light stage changes brightness and requests restoration on return. '
              'Touch, radio, CPU clock changes and storage writes are off.' if profile['stage'] == 'light'
              else 'Touch, radio, hardware brightness changes, CPU clock changes and storage writes are off.')
    note = ('# ' + profile['description'] + '\n\n'
            f"Selected Mu model {profile['model']} for stage {profile['stage']}. "
            f"Use the {profile['sku']} SKU with {profile['active']}. "
            f"The expected board ID is {profile['board_id']}, revision {profile['revision']}.\n\n"
            'This is a source package. A matching board ID and a successful build do not certify hardware. '
            'Verify the actual panel, UEFI layout, and timer interrupt before any boot. '
            f'{limits}\n\n'
            'Sources include the Mu-Silicium miatoll-3.6 model table and memory map, '
            'the SM6250 Linux drivers and the original Miatoll overlay descriptions. '
            'No device firmware, calibration or stock DTB is present.\n')
    files = {'board.dts': text, 'soc.dtsi': (HERE / 'soc.dtsi').read_text(),
             'README.md': note, 'selection.json': json.dumps(profile, sort_keys=True, indent=2) + '\n'}
    require(not dest.is_symlink(), 'refusing a symlink at the package destination')
    if dest.exists():
        require(all((dest / name).is_file() and not (dest / name).is_symlink()
                    and (dest / name).read_text() == value for name, value in files.items()),
                'a different package is already present, use a separate output directory')
        return dest
    with tempfile.TemporaryDirectory(dir=parent, prefix='.package-') as directory:
        staged = Path(directory) / profile['family']
        staged.mkdir()
        for name, value in files.items():
            (staged / name).write_text(value)
        staged.rename(dest)
    return dest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--list', action='store_true', help='show the available model and display selections')
    parser.add_argument('--model', default=os.environ.get('MODEL'), help='Mu number, full SKU or unambiguous product')
    parser.add_argument('--panel', default=os.environ.get('PANEL'), choices=DATA['panels'])
    parser.add_argument('--stage', choices=STAGES, default='first')
    parser.add_argument('--mu-dsc', type=Path, help='cross-check the selected Mu source')
    parser.add_argument('--out', type=Path, help='directory to point HAKIOS_DEVICES at')
    args = parser.parse_args()
    if args.list:
        for row in DATA['models']:
            print(row['model'], row['product'], row['sku'], row['name'])
        for key, item in DATA['panels'].items():
            print(key, item['active'])
        return
    if args.out is None or not args.model or not args.panel:
        parser.error('supply --model, --panel and --out')
    try:
        require(os.environ.get('DEVICE', DATA['family']) == DATA['family'], 'expected DEVICE=miatoll')
        if args.mu_dsc:
            verify_mu(args.mu_dsc)
        print(package(select(args.model, args.panel, args.stage), args.out))
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
