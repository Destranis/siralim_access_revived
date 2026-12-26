import csv, re

# Preserve CSV file order — this matches the game's internal spec IDs (1-based)
ordered_keys = []
descs = {}
styles = {}
with open('C:/Program Files (x86)/Steam/steamapps/common/Siralim Ultimate/localization/ui.csv', 'r', encoding='utf-8-sig') as f:
    reader = csv.reader(f)
    next(reader)
    for row in reader:
        if len(row) > 2:
            tag = row[0]
            eng = row[2]
            if tag.startswith('L_SPEC_DESC_'):
                key = tag.replace('L_SPEC_DESC_', '')
                descs[key] = eng
                ordered_keys.append(key)
            elif tag.startswith('L_SPEC_STYLE_'):
                key = tag.replace('L_SPEC_STYLE_', '')
                styles[key] = eng

# Extract display class names from "As a ClassName, ..."
class_names = {}
for key, style in styles.items():
    m = re.match(r'As (?:a |an )?([^,]+)', style)
    if m:
        class_names[key] = m.group(1).strip()

def c_escape(s):
    s = s.replace('\\', '\\\\')
    s = s.replace('"', '\\"')
    s = s.replace('\n', ' ')
    return s

# Print C struct entries — ORDER MUST MATCH CSV (= game internal spec IDs)
lines = []
lines.append('// Auto-generated spec data from localization/ui.csv')
lines.append('// ORDER MATCHES CSV FILE ORDER = game internal spec IDs (1-based)')
lines.append('// ID 1 = first entry, ID 2 = second entry, etc.')
lines.append('struct SpecInfo { const char* className; const char* style; const char* desc; };')
lines.append('static const int SPEC_COUNT = %d;' % len(ordered_keys))
lines.append('static const SpecInfo g_specData[] = {')
for key in ordered_keys:
    cn = class_names.get(key, key.title())
    style = styles.get(key, '')
    desc = descs.get(key, '')
    lines.append('    {"%s", "%s", "%s"}, // %s' % (c_escape(cn), c_escape(style), c_escape(desc), key))
lines.append('};')

with open('C:/Users/niki/Downloads/Siralim Ultimate/proxy_dll/spec_data.h', 'w', encoding='utf-8') as f:
    f.write('\n'.join(lines) + '\n')

print('Generated spec_data.h with %d entries in CSV file order' % len(ordered_keys))
for i, key in enumerate(ordered_keys):
    cn = class_names.get(key, key.title())
    print(f'  ID {i+1}: {cn} ({key})')
