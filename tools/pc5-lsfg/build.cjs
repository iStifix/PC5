// SPDX-License-Identifier: GPL-3.0-or-later
// Transform local, owned resources into a Vulkan compute graph. Never execute
// Windows code or save disassembly. No network access in this stage.
"use strict";
const fs = require("node:fs");
const path = require("node:path");
const {execFileSync} = require("node:child_process");
const assert = require("node:assert/strict");
const [root, dll, destination] = process.argv.slice(2);
const NG = require(path.resolve(root,"ngbuilder.js"));
const DX = require(path.resolve(root,"dxbc2glsl.js"));
const data = require(path.resolve(root,"lsfg4-data.js"));
const sizes = ["1920x1080", "2560x1440", "3840x2160"];
const parts = [];
function words(...args) {
    const p = Buffer.alloc(4*args.length);
    args.forEach((v,i) => p.writeUInt32LE(v,i*4));
    parts.push(p);
}
function compile(src) {
    const dir = fs.mkdtempSync(path.join(root,"shader-"));
    const raw = path.join(dir, "input.spv"), opt = path.join(dir, "opt.spv");
    const flags = ["--target-env","vulkan1.1"];
    try {
        execFileSync("glslangValidator", ["--stdin","-S","comp","-V",...flags,"-o",raw],
                     {input:src,stdio:["pipe","ignore","ignore"],timeout:20000});
        execFileSync("spirv-opt", ["-Os","--strip-debug","--target-env=vulkan1.1",raw,"-o",opt],
                     {stdio:"ignore",timeout:20000});
        execFileSync("spirv-val", [...flags,opt],{stdio:"ignore",timeout:20000});
        const buf=fs.readFileSync(opt);
        assert.equal(buf.readUInt32LE(0),0x07230203);
        return buf;
    } finally {
        for (const file of [raw,opt]) if(fs.existsSync(file)) fs.unlinkSync(file);
        fs.rmdirSync(dir);
    }
}
async function build() {
    const image = fs.readFileSync(dll);
    assert.equal(await NG.sha256hex(image), data.dllSha256, "Unsupported local Lossless.dll");
    const shaders = await NG.shadersOfDll(image,data);
    assert.equal(shaders.size,32);
    const graphs=[];
    for(const size of sizes) {
        const g = NG.parsePackText(await NG.packText(data.packs[size][50]),size);
        assert.equal(g.frame.join("x"),size);
        assert.equal(g.states,2);
        assert.equal(g.phase,20);
        assert.equal(g.block.length,32);
        assert.equal(g.shaders.length,32);
        if (graphs.length) assert.deepEqual(g.shaders,graphs[0].shaders);
        graphs.push(g);
    }
    // PC5's container is for Vulkan, distinct from a console-native FGNG
    // PM4 pack. Share one shader table across all three output sizes.
    parts.push(Buffer.from("PC5LSV01"));
    words(32,graphs.length);
    const signatures=[];
    for(const name of graphs[0].shaders) {
        const [stem,id,formats]=data.shaders.find(row=>row[0]+".ngs"===name);
        const source=DX.translate(DX.asmOfDxbc(shaders.get(Number(id))),
                      {input:"RCDATA_"+id+".dxbc.asm",output:stem+".comp",uavFormat:formats});
        const layout=[...source.matchAll(/binding = (\d+).*?uniform ([^\n]+)/g)]
                     .map(m=>[Number(m[1]),m[2].startsWith("sampler2D")?1:m[2].startsWith("writeonly")?2:0]);
        assert(layout.length && layout.length<=17);
        signatures.push(layout);
        const code=compile(source);
        words(code.length); parts.push(code);
    }
    for(const g of graphs) {
        words(...g.frame,g.images.length,g.phase);
        parts.push(Buffer.from(g.block));
        for(const img of g.images) words(...img);
        assert.equal(g.lists.length,4);
        for(let state=0;state<2;state++) for(let kind=0;kind<2;kind++) {
            const list=g.lists.find(l=>l.kind===kind && l.state===state);
            assert.equal(list.passes.length,kind ? 1 : (g.frame[0]===3840?332:300));
            words(list.passes.length);
            for(const p of list.passes) {
                assert.deepEqual(p.binds.map(b=>b.slice(0,2)),signatures[p.shader]);
                words(p.shader,p.gx,p.gy,p.binds.length);
                for(const b of p.binds) words(...b);
                parts.push(Buffer.alloc(20*(17-p.binds.length)));
            }
        }
    }
    const out=Buffer.concat(parts);
    assert(out.length<=4*1024*1024);
    fs.writeFileSync(destination,out,{flag:"wx",mode:0o600});
    console.log("Local LSFG 4: verified 32 shader resources, 32 validated SPIR-V modules, 3 output sizes, flow 50%,",out.length,"bytes");
}
build().catch(err=>{console.error("LSFG build refused:",err.message.slice(0,140));process.exitCode=1;});
