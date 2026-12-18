// Normal application builds use the checked-in files.
const fs = require('node:fs');
const path = require('node:path');
const { Resvg } = require('@resvg/resvg-js');

const palettes = {
    blue:   ['#378bff', '#2455d9', '#142780', '#a0eaff', '#53ffe2'],
    ocean:  ['#12b9cb', '#007789', '#013856', '#affffc', '#ffdf81'],
    violet: ['#ab71ff', '#6635ca', '#301469', '#e1c8ff', '#83ffec'],
    ember:  ['#ff8845', '#cf374f', '#781449', '#ffdac0', '#ffef87'],
};
const marks = {
    star: null, // Original artwork
    fish: 'M61 82Q79 58 98 76L111 67V97L98 88Q79 106 61 82Z M74 81a3 3 0 1 0 6 0 3 3 0 1 0-6 0Z',
    wave: 'M61 79H72L80 57H86L93 88L98 79H111V86H103L95 103H89L82 73L77 86H61Z',
};

const [base, palette = 'blue', mark = 'star'] = process.argv.slice(2);
if (!base || !Object.hasOwn(palettes, palette) || !Object.hasOwn(marks, mark) || process.argv.length > 5) {
    console.error('Usage: node generate.cjs OUTPUT_BASE [blue|ocean|violet|ember] [star|fish|wave]');
    process.exit(1);
}
let svg = fs.readFileSync(path.join(__dirname, 'FantasyHost.svg'), 'utf8');
palettes.blue.forEach((color, index) => {
    svg = svg.replaceAll(color, palettes[palette][index]);
});
if (marks[mark]) {
    svg = svg.replace(/(<path id="mark" [^>]* d=")[^"]+"/, '$1' + marks[mark] + '"');
}

function png(source, size) {
    return new Resvg(source, {
        fitTo: { mode: 'width', value: size },
        font: { loadSystemFonts: false },
    }).render().asPng();
}

function ico() {
    const sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256];
    const directory = Buffer.alloc(6 + 16 * sizes.length);
    directory.writeUInt16LE(1, 2);
    directory.writeUInt16LE(sizes.length, 4);
    let offset = directory.length;
    const images = sizes.map((size, i) => {
        const data = png(svg, size);
        const entry = 6 + i * 16;
        directory[entry] = directory[entry + 1] = size % 256; // 0 denotes 256 px.
        directory.writeUInt16LE(1, entry + 4);
        directory.writeUInt16LE(32, entry + 6);
        directory.writeUInt32LE(data.length, entry + 8);
        directory.writeUInt32LE(offset, entry + 12);
        offset += data.length;
        return data;
    });
    return Buffer.concat([directory, ...images]);
}

function chunk(type, data) {
    const header = Buffer.alloc(8);
    header.write(type);
    header.writeUInt32BE(8 + data.length, 4);
    return Buffer.concat([header, data]);
}

function icns() {
    // Inset the tile for the macOS Dock. Include standard and Retina representations.
    const inset = svg.replace('viewBox="0 0 128 128"', 'viewBox="-12 -12 152 152"');
    const sizes = { icp4: 16, icp5: 32, icp6: 64, ic07: 128, ic08: 256, ic09: 512,
                    ic11: 32, ic12: 64, ic13: 256, ic14: 512, ic10: 1024 };
    const images = Object.entries(sizes).map(([type, size]) => chunk(type, png(inset, size)));
    return chunk('icns', Buffer.concat(images));
}

fs.mkdirSync(path.dirname(base), { recursive: true });
fs.writeFileSync(base + '.png', png(svg, 512));
fs.writeFileSync(base + '.ico', ico());
fs.writeFileSync(base + '.icns', icns());
