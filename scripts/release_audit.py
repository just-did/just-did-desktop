"""Fail-closed provenance, package inventory and PE closure for Windows releases."""
import argparse
import datetime
import uuid
import hashlib
import io
import json
import os
import posixpath
import re
import shutil
import struct
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path, PurePosixPath

QT_VERSION = "6.8.3"
MODULES = {
    "qtbase": ("c07c2d5a527a644d36e7853d55132ae38921682f",
               "qtbase-everywhere-src-6.8.3.tar.xz", "56001b905601bb9023d399f3ba780d7fa940f3e4861e496a7c490331f49e0b80"),
    "qtdeclarative": ("2ec235a2235a119887683e55787b93f99dc5f12f",
                      "qtdeclarative-2ec235a2235a119887683e55787b93f99dc5f12f.tar.gz", "d41cef3dd3c29f2368e94e24000164d264d4eaf2de12a0b7cd0dcde57dffc37d"),
    "qtsvg": ("c75099a75e81df35e7347a65e301bbf1011831a5",
              "qtsvg-everywhere-src-6.8.3.tar.xz", "35eb516460f00f264eb504baa253432384351cf23fb9980a5857190e8deef438"),
}
SOURCES = [
    ("mesa-11.2.2.tar.xz", "https://archive.mesa3d.org/older-versions/11.x/11.2.2/mesa-11.2.2.tar.xz",
     "40e148812388ec7c6d7b6657d5a16e2e8dabba8b97ddfceea5197947647bdfb4"),
    ("llvm-3.6.2.src.tar.xz", "https://releases.llvm.org/3.6.2/llvm-3.6.2.src.tar.xz",
     "f60dc158bfda6822de167e87275848969f0558b3134892ff54fced87e4667b94"),
]
MESA_DLL_HASH = "b04de4541863bc7d8879040a78889c4849c1b1da2784c4630f734c146c2998ce"
MESA_BINARY_ARCHIVE = {
    "url": "https://download.qt.io/development_releases/prebuilt/llvmpipe/windows/opengl32sw-64-mesa_11_2_2-signed_sha256.7z",
    "sha256": "c61f801c1760aa24b02c7a8354323cddf368b86f8f5c34b50b3b224f7d728afd",
    "sha1": "58f948746696b17a594b2f542e87b0e831b28dc3",
    "member": "opengl32sw.dll", "memberSha256": MESA_DLL_HASH,
    "evidence": "Official Qt .7z was independently unpacked with CMake libarchive; its DLL equals the installed SDK byte-for-byte.",
}
MESA_QTDOC = ("qtdoc-everywhere-src-6.8.3.tar.xz",
    "https://download.qt.io/archive/qt/6.8/6.8.3/submodules/qtdoc-everywhere-src-6.8.3.tar.xz",
    "f55371489e97325ec8e9e8683ec6f9f581a20a8b27736e2b4df8a8414fddeb59")
MESA_PROVISION = ("qt5-v6.8.3-provisioning.tar.gz",
    "https://codeload.github.com/qt/qt5/tar.gz/refs/tags/v6.8.3",
    "70580a152f00458defc67cdc756ef5b4fd1e72826965e786686b9dd1a40ca7ca")
MESA_QT_ATTRIBUTION_HASH = "04b5428ca2d8d877ab9ceb7735e93cce24da2b26d606c42566d7573c9a0d9655"
MESA_NOTICE_DIR = "licenses/mesa-llvm-notices"
MESA_NOTICE_HASHES = {
    'licenses/mesa-llvm-notices/Qt-6.8.3-Windows-llvmpipe-attribution.txt': '04b5428ca2d8d877ab9ceb7735e93cce24da2b26d606c42566d7573c9a0d9655',
    'licenses/mesa-llvm-notices/include-llvm-Support-MD5.h-notice.txt': 'cf269ed6534da78a943d14b258f988b9ff81e84cf2f505d701878412c9463d75',
    'licenses/mesa-llvm-notices/lib-Support-MD5.cpp-notice.txt': '59a0d2fd71bea59e37b3284f962d2a5a7a0cb63290df174801a18212695b2130',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz-copyright-headers.txt': '1fe0107e542bf6a10cc50b9a5b2b7d690d8d2bff6971b8fd3ac6d0b8a862ea91',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/LICENSE.TXT': 'e3bc36440fc927c62d5cc24efeefe225a14d4e34ffeb0c92e430625cce9ee444',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/autoconf/LICENSE.TXT': 'a63ee63574ed21e930765c4418a4fa2fa571b72c47cd023ee588dbf8b21fb4ee',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/include/llvm/Support/LICENSE.TXT': 'a012d664e4e01df52a65b2eeafdfb8aeb856fec0e6c372265d01b0109c3f5e2a',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/lib/Support/COPYRIGHT.regex': '0424e57d4303164dc59a8509c20dae0518b853692e5c2b0e98b11816fdbc97c7',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/lib/Target/ARM/LICENSE.TXT': '28cbd5f6dac844fc3d94e879dba83c3ca87328ece8e0d388284f8cec6a042a97',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/test/YAMLParser/LICENSE.txt': 'd0d8b09800a45cd982e9568fc7669d9c1a4c330e275a821bbe24d54366d16fe9',
    'licenses/mesa-llvm-notices/llvm-3.6.2.src.tar.xz/utils/unittest/googletest/LICENSE.TXT': '9702de7e4117a8e2b20dafab11ffda58c198aede066406496bef670d40a22138',
    'licenses/mesa-llvm-notices/mesa-11.2.2.tar.xz-copyright-headers.txt': '2e6271fc6bd693377fd36bc566f1ae2aa56cf204a207b8043f399675b469de0c',
    'licenses/mesa-llvm-notices/mesa-11.2.2.tar.xz/docs/COPYING': 'e8800bd573e8f844a5b87cf43cc4d55767314b4e95a6092cf26ce9c6ed00b877',
    'licenses/mesa-llvm-notices/mesa-11.2.2.tar.xz/docs/license.html': '288ddfae338be168ef2492c21de42ee2f5c8ebc5a734b4e58b37007141bc2d6d',
    'licenses/mesa-llvm-notices/mesa-11.2.2.tar.xz/src/mapi/glapi/gen/license.py': '9f11bc368fa08ad8a0fed990e5d54235425e4d1908625a4b06e860bb9aa1352a',
}
MESA_LIMITATION = ("Exact 2016 Qt patched build recipe/source not available; source archives are upstream references, "
    "not the exact corresponding source of this binary. Qt identifies the Windows prebuilt as MIT/Boost; "
    "LLVM 3.6.2 identifies NCSA and additional permissive terms. Binary redistribution requires notice "
    "preservation, not LGPL-style corresponding source. No guarantee of legal compliance is implied.")
# Offline Jieba segmentation: exact committed upstream source subset only.
JIEBA_ARCHIVES = {
    "cppjieba": {
        "version": "v5.6.7", "commit": "b3602bef7d1f67521a61788a74fb5801a0e62cd3",
        "url": "https://codeload.github.com/yanyiwu/cppjieba/tar.gz/b3602bef7d1f67521a61788a74fb5801a0e62cd3",
        "sha256": "71dbdd893a2e1336ea3e8d4e580669dbcf2fd5bbb0618dba3dd2689092efcef3",
    },
    "limonp": {
        "version": "v1.0.2", "commit": "9d74077dfcdf8073536c97a00bb79d7a3c3fdaba",
        "url": "https://codeload.github.com/yanyiwu/limonp/tar.gz/9d74077dfcdf8073536c97a00bb79d7a3c3fdaba",
        "sha256": "2fff67ade507900ab7acb3c630b7b91232ff882f1b6240990875056befaa731b",
    },
}
JIEBA_DICTIONARY = {
    "jieba.dict.utf8": "6f7d4350e8861ef4139b2e3a6fad05430c19ae71f4b8378190edecac8aae2e6a",
    "hmm_model.utf8": "f17790586ac86dd048c8adffed052c4bd2b28ed0682972c1275e59040c0589a7",
}
JIEBA_LICENSES = {"LICENSE": "cppjieba-LICENSE.txt", "LICENSE-limonp": "limonp-LICENSE.txt"}
JIEBA_HEADERS = {
    "cppjieba": ("DictTrie FullSegment HMMModel HMMSegment MixSegment MPSegment PosTagger "
                 "PreFilter QuerySegment SegmentBase SegmentTagged Trie Unicode UnicodeFile").split(),
    "limonp": "Logging LocalVector StdExtension StringUtil".split(),
}
JIEBA_LIMITATION = (
    "The pinned upstream repositories mark their distribution MIT; the exact two UTF-8 "
    "dictionary/model files are supplied by CppJieba under that repository license. "
    "No independent earlier training-data provenance was established. Only reviewed "
    "used headers, those runtime assets and the upstream licenses are redistributed; "
    "upstream examples, benchmarks, test corpora and keyword extraction data are omitted."
)

FORBIDDEN = ("qt6httpserver", "qt6websockets", "qthttpserver", "qtwebsockets")
CRT = set(("concrt140.dll msvcp140.dll msvcp140_1.dll msvcp140_2.dll "
           "msvcp140_atomic_wait.dll msvcp140_codecvt_ids.dll vccorlib140.dll "
           "vcruntime140.dll vcruntime140_1.dll vcruntime140_threads.dll").split())
# Only Windows inbox DLLs, not arbitrary files found in System32 (e.g. redists).
WINDOWS = set(("advapi32 authz imagehlp uiautomationcore odbc32 bcrypt bcryptprimitives cfgmgr32 comctl32 comdlg32 combase crypt32 "
               "d2d1 d3d9 d3d11 d3d12 dcomp dnsapi dwmapi dwrite dxgi gdi32 gdi32full "
               "hid imm32 iphlpapi kernel32 kernelbase mpr msvcrt msimg32 ncrypt netapi32 "
               "normaliz ntdll ole32 oleacc oleaut32 opengl32 powrprof propsys psapi rpcrt4 "
               "secur32 setupapi shcore shell32 shlwapi user32 userenv usp10 uxtheme version "
               "win32u winhttp wininet winmm winspool wintrust wldap32 ws2_32 wtsapi32 "
               "windowscodecs runtimeobject dxcore winusb avrt cryptbase ucrtbase").split())
WINDOWS = {x + ".dll" for x in WINDOWS}

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def sha(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda:f.read(1024*1024), b""): h.update(block)
    return h.hexdigest()

def dump(path,obj):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(json.dumps(obj,ensure_ascii=False,indent=2,sort_keys=True)+"\n",encoding="utf-8")

def fetch(cache,name,url,digest):
    cache.mkdir(parents=True,exist_ok=True)
    p=cache/name
    if p.exists():
        require(sha(p)==digest, f"Cache hash mismatch: {p}; do not overwrite; remove the bad cache separately.")
        return p
    with tempfile.NamedTemporaryFile(dir=cache,suffix=".download",delete=False) as f: tmp=Path(f.name)
    try:
        subprocess.run(["curl.exe","-fsSL","--retry","2","--connect-timeout","20","--max-time","300","-o",str(tmp),url],check=True)
        require(sha(tmp)==digest,f"Download hash mismatch: {name}")
        tmp.replace(p)
    finally:
        if tmp.exists():tmp.unlink()
    return p

def pe_imports(path):
    """Read PE32/PE32+ import and delay-import descriptors, requiring x64."""
    data=path.read_bytes()
    def u16(off):return struct.unpack_from("<H",data,off)[0]
    def u32(off):return struct.unpack_from("<I",data,off)[0]
    def u64(off):return struct.unpack_from("<Q",data,off)[0]
    require(data[:2]==b"MZ",f"Not PE: {path}")
    pe=u32(0x3c)
    require(data[pe:pe+4]==b"PE\0\0" and u16(pe+4)==0x8664,f"Not x64 PE: {path}")
    nsect=u16(pe+6); opt=pe+24; optsiz=u16(pe+20)
    require(u16(opt)==0x20b and optsiz>=112,f"Not PE32+: {path}")
    base=u64(opt+24); ndir=u32(opt+108); sec=opt+optsiz
    sections=[]
    for i in range(nsect):
        q=sec+40*i; sections.append((u32(q+12),u32(q+8),u32(q+20),u32(q+16)))
    def rva_to_off(rva,n=1):
        for va,vs,raw,rs in sections:
            if va<=rva and rva-va+n<=rs and rva-va<max(vs,rs):
                off=raw+rva-va
                require(off+n<=len(data),"Truncated PE data")
                return off
        require(rva+n<=u32(opt+60) and rva+n<=len(data),f"Unmapped RVA {rva:x} in {path}")
        return rva
    def name(rva):
        p=rva_to_off(rva); end=data.find(b"\0",p,p+512)
        require(end>=0,f"Invalid PE import name: {path}")
        text=data[p:end].decode("ascii").lower()
        require(re.fullmatch(r"[a-z0-9_.-]+\.dll",text),f"Unexpected PE import {text}")
        return text
    result={}
    for idx,cols,label in ((1,5,"normal"),(13,8,"delay")):
        if idx>=ndir or 112+(idx+1)*8>optsiz:result[label]=[];continue
        rva,size=struct.unpack_from("<II",data,opt+112+idx*8)
        arr=[]
        if rva:
            require(size>=cols*4 and size<1024*1024,f"Invalid {label} table {path}")
            for rel in range(0,size,cols*4):
                off=rva_to_off(rva+rel,cols*4)
                fields=struct.unpack_from("<"+"I"*cols,data,off)
                if not any(fields):break
                addr=fields[3] if idx==1 else fields[1]
                if idx==13 and not (fields[0]&1):addr-=base
                arr.append(name(addr))
            else: raise RuntimeError(f"Unterminated {label} table {path}")
        result[label]=sorted(set(arr))
    return result

def pe_closure(stage):
    entries={}
    dlls={}
    for p in stage.rglob("*"):
        if p.is_file() and p.suffix.lower() in (".dll",".exe"):
            rel=p.relative_to(stage).as_posix()
            require(not any(x in rel.lower() for x in FORBIDDEN),f"Forbidden Qt dependency: {rel}")
            if p.suffix.lower()==".dll":dlls.setdefault(p.name.lower(),[]).append(rel)
            entries[rel]=pe_imports(p)
    require(set(dlls).issuperset({"qt6core.dll","qt6network.dll","qt6quick.dll","qt6sql.dll"}),"Required Qt modules missing")
    for rel,imports in entries.items():
        for kind,names in imports.items():
            for dep in names:
                require(not any(x in dep for x in FORBIDDEN),f"Forbidden PE {kind} import {dep} in {rel}")
                require(dep in dlls or dep in WINDOWS or re.fullmatch(r"(api|ext)-ms-win-[a-z0-9-]+\.dll",dep),
                        f"Unresolved PE {kind} import {dep} in {rel}")
    return entries

def notice_name(name):
    parts=PurePosixPath(name).parts
    base=parts[-1].upper()
    return "LICENSES" in parts or base.startswith(("LICENSE","COPYING","NOTICE","COPYRIGHT")) or base in ("QT_ATTRIBUTION.JSON","REUSE.TOML")

def collect_notices(archive,dest,expected_root=None,expected_tag=None):
    """Read selected license/attribution files, not extract source trees."""
    written={}
    attribution_files=[]
    root=None; tag=None
    with tarfile.open(archive,"r|*") as t:
        for m in t:
            if not m.isfile():continue
            q=PurePosixPath(m.name)
            require(not q.is_absolute() and ".." not in q.parts and len(q.parts)>=2,"Unsafe source archive member")
            if root is None:root=q.parts[0]
            require(q.parts[0]==root,"Unexpected archive top-level")
            rel=PurePosixPath(*q.parts[1:]).as_posix()
            if rel==".tag":tag=t.extractfile(m).read().decode().strip();continue
            if not notice_name(rel):continue
            require(m.size<=16*1024*1024,f"Oversize notice {m.name}")
            value=t.extractfile(m).read()
            out=dest/Path(rel);out.parent.mkdir(parents=True,exist_ok=True);out.write_bytes(value);written[rel]=True
            if rel.endswith("qt_attribution.json"):attribution_files.append((rel,value))
    if expected_root:require(root==expected_root,f"Source archive root mismatch: {archive}")
    if expected_tag:require(tag==expected_tag,f"Source tag mismatch: {archive}: {tag}")
    wanted=set()
    for rel,value in attribution_files:
        # Some upstream Qt 6.8.3 attribution JSON contains literal control
        # characters in prose. Preserve the original bytes and parse tolerantly.
        parsed=json.loads(value,strict=False)
        if isinstance(parsed,dict):parsed=[parsed]
        for block in parsed:
            names=block.get("LicenseFiles",block.get("LicenseFile",[]))
            if isinstance(names,str):names=[names]
            for n in names:
                if not n:continue
                full=posixpath.normpath(posixpath.join(posixpath.dirname(rel),n))
                require(not full.startswith("../") and not full.startswith("/"),f"Unsafe attribution license path {full}")
                if full not in written:wanted.add(full)
    if wanted:
        with tarfile.open(archive,"r|*") as t:
            for m in t:
                rel=PurePosixPath(*PurePosixPath(m.name).parts[1:]).as_posix()
                if m.isfile() and rel in wanted:
                    require(m.size<=16*1024*1024,f"Oversize notice {m.name}")
                    out=dest/Path(rel);out.parent.mkdir(parents=True,exist_ok=True);out.write_bytes(t.extractfile(m).read());wanted.remove(rel)
                    if not wanted:break
    require(not wanted,f"Missing attribution licenses in {archive.name}: {sorted(wanted)}")
    require(written,f"No license notices in {archive}")
    return {"archiveRoot":root,"tag":tag,"attributions":len(attribution_files)}

def archive_member(archive,suffix):
    with tarfile.open(archive,"r|*") as t:
        for m in t:
            if m.isfile() and m.name.endswith("/"+suffix):
                require(m.size<16*1024*1024,"Oversized evidence member")
                return t.extractfile(m).read()
    raise RuntimeError("Missing evidence member: "+suffix)


def upstream_copyright_headers(archive,dest):
    # Mesa component-level copyrights reside in individual files, not only
    # docs/license.html; LLVM's top-level license also identifies exceptions.
    # Carry original leading comment notices as a conservative superset, without
    # asserting that every source file was linked into Qt's independent binary.
    seen={}
    with tarfile.open(archive,"r|*") as t:
        for m in t:
            if not m.isfile() or m.size>4*1024*1024:continue
            p=PurePosixPath(m.name)
            if p.suffix.lower() not in (".c",".cpp",".cc",".h",".hpp",".inl",".inc",".ll",".py",".def",".S".lower(),".asm",".td"):continue
            b=t.extractfile(m).read(32768).replace(b"\r\n",b"\n")
            if b"\0" in b:continue
            for c in re.findall(rb"/\*.*?\*/|(?:^[ \t]*(?://|#|;)[^\n]*\n)+",b,re.M):
                # C block comments spanning lines are handled below.
                if re.search(rb"copyright|public domain",c,re.I) and re.search(rb"licen[sc]e|redistribut|permission|public domain",c,re.I):
                    seen.setdefault(c,[]).append(m.name)
            for c in re.findall(rb"/\*.*?\*/",b,re.S):
                if re.search(rb"copyright|public domain",c,re.I) and re.search(rb"licen[sc]e|redistribut|permission|public domain",c,re.I):
                    seen.setdefault(c,[]).append(m.name)
    require(seen,"Missing upstream per-file copyright notices")
    with dest.open("wb") as f:
        f.write(b"Original upstream source-file copyright/license comments (conservative superset; not a linked-file inventory).\n")
        for c,paths in sorted(seen.items(),key=lambda pair:pair[1][0]):
            f.write(b"\n--- "+"; ".join(sorted(set(paths))).encode("utf-8")+b" ---\n"+c+b"\n")
    return {"uniqueNoticeHeaders":len(seen),"sha256":sha(dest)}


def audit_mesa(cache,qt,stage,licenses,cmake):
    mesa=stage/"opengl32sw.dll"
    require(mesa.is_file(),"Required software-OpenGL fallback missing")
    require(sha(mesa)==MESA_DLL_HASH and sha(qt/"bin/opengl32sw.dll")==MESA_DLL_HASH,"Unknown Mesa llvmpipe binary")
    archive=fetch(cache,"opengl32sw-64-mesa_11_2_2-signed_sha256.7z",MESA_BINARY_ARCHIVE["url"],MESA_BINARY_ARCHIVE["sha256"])
    require(hashlib.sha1(archive.read_bytes()).hexdigest()==MESA_BINARY_ARCHIVE["sha1"],"Mesa archive provisioning SHA1 mismatch")
    provision=fetch(cache,*MESA_PROVISION)
    recipe=archive_member(provision,"coin/provisioning/common/windows/mesa_llvmpipe.ps1")
    require(b'$version = "11_2_2"' in recipe and MESA_BINARY_ARCHIVE["sha1"].encode() in recipe
            and b'opengl32sw-64-mesa_$version-signed_sha256.7z' in recipe,"Official Qt provisioning evidence mismatch")
    with tempfile.TemporaryDirectory(dir=cache) as td:
        subprocess.run([str(cmake),"-E","tar","xf",str(archive)],cwd=td,check=True)
        members=list(Path(td).rglob("opengl32sw.dll"))
        require(len(members)==1 and sha(members[0])==MESA_DLL_HASH,"Official Qt Mesa archive member mismatch")
    doc=fetch(cache,*MESA_QTDOC)
    raw=archive_member(doc,"doc/src/legal/licenses.qdoc")
    require(hashlib.sha256(raw).hexdigest()=="167633750d3b3a0c06babdcb8d7448eba64a3e5872dbd6c36a5f847c371ebd2d","Qt attribution source mismatch")
    raw=raw.replace(b"\r\n",b"\n"); start=raw.index(b"\\page qt-attribution-llvmpipe.html"); block=raw[start:raw.index(b"*/",start)]
    require(b"Shipped as part of the binary packages for Windows (opengl32sw.dll)" in block
            and b"MIT License and Boost Software License 1.0" in block,"Qt Windows Mesa attribution incomplete")
    notices=b"\n\n".join(b"\n".join(line[4:] if line.startswith(b"    ") else line for line in n.strip(b"\n").split(b"\n"))
                               for n in re.findall(rb"\\badcode\s*\n(.*?)\\endcode",block,re.S))+b"\n"
    require(hashlib.sha256(notices).hexdigest()==MESA_QT_ATTRIBUTION_HASH,"Qt Mesa license text mismatch")
    out=licenses/"mesa-llvm-notices"; out.mkdir(exist_ok=True)
    (out/"Qt-6.8.3-Windows-llvmpipe-attribution.txt").write_bytes(notices)
    supplemental={}
    for name,url,digest in SOURCES:
        source=fetch(cache,name,url,digest)
        dest=out/(name+"-copyright-headers.txt")
        supplemental[name]=upstream_copyright_headers(source,dest)
    # Explicitly include upstream notices named by the LLVM 3.6.2 license.
    # MD5 is licensed in a leading C comment (not a separate LICENSE file).
    llvm=cache/SOURCES[1][0]
    for suffix in ("lib/Support/MD5.cpp","include/llvm/Support/MD5.h"):
        content=archive_member(llvm,suffix)
        require(b"Alexander Peslyak" in content.split(b"*/",1)[0],"Missing LLVM MD5 attribution")
        (out/(suffix.replace("/","-")+"-notice.txt")).write_bytes(content.split(b"*/",1)[0]+b"*/\n")
    require((out/SOURCES[0][0]/"docs/license.html").is_file()
            and (out/SOURCES[1][0]/"LICENSE.TXT").is_file()
            and (out/SOURCES[1][0]/"lib/Support/COPYRIGHT.regex").is_file(),"Missing Mesa/LLVM original licenses")
    evidence={"binaryArchive":MESA_BINARY_ARCHIVE,"qtProvisioningArchive":{"url":MESA_PROVISION[1],"sha256":MESA_PROVISION[2]},
        "qtAttributionSource":{"url":MESA_QTDOC[1],"sha256":MESA_QTDOC[2],"page":"https://doc.qt.io/qt-6.8/qt-attribution-llvmpipe.html", "noticeSha256":MESA_QT_ATTRIBUTION_HASH},
        "upstreamCopyrightHeaders":supplemental,"patchedBuildSourceAvailable":False,"limitation":MESA_LIMITATION,
        "noticeFiles":{p.relative_to(stage).as_posix():sha(p) for p in sorted(out.rglob("*")) if p.is_file()}}
    require(evidence["noticeFiles"]==MESA_NOTICE_HASHES,"Mesa original notice inventory differs from reviewed upstream evidence")
    dump(out/"evidence.json",evidence)
    return evidence


def verify_mesa(stage,manifest):
    evidence=json.loads((stage/MESA_NOTICE_DIR/"evidence.json").read_text(encoding="utf-8"))
    require(evidence==manifest.get("mesaEvidence"),"Mesa evidence mismatch")
    require(sha(stage/"opengl32sw.dll")==MESA_DLL_HASH and evidence["binaryArchive"]==MESA_BINARY_ARCHIVE,
            "Unknown Mesa binary origin")
    require(evidence["qtProvisioningArchive"]=={"url":MESA_PROVISION[1],"sha256":MESA_PROVISION[2]}
            and evidence["qtAttributionSource"]["sha256"]==MESA_QTDOC[2]
            and evidence["patchedBuildSourceAvailable"] is False,"Mesa origin or limitation mismatch")
    require(sha(stage/MESA_NOTICE_DIR/"Qt-6.8.3-Windows-llvmpipe-attribution.txt")==MESA_QT_ATTRIBUTION_HASH,"Official Qt Mesa attribution changed")
    for name,_,digest in SOURCES:
        require(any(r.get("archive")==name and r.get("sha256")==digest for r in manifest["qtSources"]),"Missing pinned upstream Mesa/LLVM references")
        require(evidence["upstreamCopyrightHeaders"][name]["uniqueNoticeHeaders"]>0,"Missing upstream notices")
    expected={p.relative_to(stage).as_posix():sha(p) for p in (stage/MESA_NOTICE_DIR).rglob("*") if p.is_file() and p.name!="evidence.json"}
    require(expected==evidence["noticeFiles"]==MESA_NOTICE_HASHES,"Mesa notice inventory mismatch")


def git_sha(repo):
    # Only command-scoped safe.directory; never alter user settings.
    return subprocess.check_output(["git","-c",f"safe.directory={repo.as_posix()}","-C",str(repo),"rev-parse","HEAD"],text=True).strip()

def compare_archive_tree(root,archive):
    found=set(); changed_endings=0
    with tarfile.open(archive,"r|*") as t:
        for member in t:
            if member.isdir():continue
            require(member.isfile(),"Unexpected non-regular dependency archive member")
            path=PurePosixPath(member.name)
            require(not path.is_absolute() and ".." not in path.parts and len(path.parts)>1,"Unsafe archive path")
            rel=PurePosixPath(*path.parts[1:]).as_posix()
            actual=root/Path(rel)
            require(actual.is_file() and not actual.is_symlink(),f"Missing source file: {actual}")
            pinned=t.extractfile(member).read();built=actual.read_bytes()
            if built!=pinned:
                # Local Windows git archive can apply core.autocrlf. Never
                # permit differences except CRLF conversion in text files.
                require(b"\0" not in built and b"\0" not in pinned
                        and built.replace(b"\r\n",b"\n")==pinned.replace(b"\r\n",b"\n"),
                        f"Unverified modified source: {actual}")
                changed_endings+=1
            found.add(rel)
    actual_paths={f.relative_to(root).as_posix() for f in root.rglob("*") if f.is_file()}
    require(found==actual_paths,f"Unexpected local dependency files: {sorted(actual_paths-found)}")
    return {"verifiedFiles":len(found),"crlfOnlyFiles":changed_endings}

def jieba_inventory(info):
    require(info.get("schema")==1 and info.get("license")=="MIT"
            and info.get("archives")==JIEBA_ARCHIVES,"Unknown offline segmentation source pins")
    expected={"LICENSE":("cppjieba","LICENSE"),"LICENSE-limonp":("limonp","LICENSE")}
    expected.update({"dict/"+name:("cppjieba","dict/"+name) for name in JIEBA_DICTIONARY})
    for component,headers in JIEBA_HEADERS.items():
        for header in headers:
            rel=f"include/{component}/{header}.hpp"
            expected[rel]=(component,rel)
    records={}
    for entry in info.get("files",[]):
        rel=entry.get("path")
        require(rel in expected and rel not in records,"Unknown/duplicate segmentation source path")
        component,upstream=expected[rel]
        member=f"{component}-{JIEBA_ARCHIVES[component]['commit']}/{upstream}"
        require(entry.get("archive")==component and entry.get("member")==member
                and re.fullmatch("[a-f0-9]{64}",entry.get("sha256","")) is not None,
                "Invalid segmentation archive member metadata")
        records[rel]=entry
    require(set(records)==set(expected),"Incomplete offline segmentation source inventory")
    for name,digest in JIEBA_DICTIONARY.items():
        require(records["dict/"+name]["sha256"]==digest,"Unreviewed segmentation dictionary revision")
    return records

def jieba_runtime(stage,records):
    folder=stage/"search-dictionary"
    require(folder.is_dir() and not folder.is_symlink(),"Missing offline segmentation resources")
    require({p.name for p in folder.iterdir()}==set(JIEBA_DICTIONARY),"Unexpected segmentation runtime inventory")
    for name,digest in JIEBA_DICTIONARY.items():
        p=folder/name
        require(p.is_file() and not p.is_symlink()
                and sha(p)==digest==records["dict/"+name]["sha256"],
                "Offline segmentation runtime source mismatch: "+name)

def audit_jieba(repo,stage,licenses,cache,source_stage,source_records):
    vendor=repo/"third_party/cppjieba"
    info=json.loads((vendor/"UPSTREAM.json").read_text(encoding="utf-8"))
    records=jieba_inventory(info)
    actual={p.relative_to(vendor).as_posix() for p in vendor.rglob("*") if p.is_file()}
    require(actual==set(records)|{"UPSTREAM.json"},"Unexpected segmentation vendor inventory")
    for component,pin in JIEBA_ARCHIVES.items():
        archive=fetch(cache,f"{component}-{pin['commit']}.tar.gz",pin["url"],pin["sha256"])
        with tarfile.open(archive,"r:*") as source:
            for rel,entry in records.items():
                if entry["archive"]!=component: continue
                p=vendor/rel
                member=source.getmember(entry["member"])
                require(member.isfile() and p.is_file() and not p.is_symlink(),
                        "Non-regular segmentation source: "+rel)
                from_upstream=source.extractfile(member).read()
                require(hashlib.sha256(from_upstream).hexdigest()==entry["sha256"]
                        and p.read_bytes()==from_upstream,
                        "Vendor segmentation source differs from pinned upstream: "+rel)
    jieba_runtime(stage,records)
    for name,notice in JIEBA_LICENSES.items():
        shutil.copy2(vendor/name,licenses/notice)
    shutil.copy2(vendor/"UPSTREAM.json",licenses/"cppjieba-UPSTREAM.json")
    # Exact used-source subset, not upstream benchmark/test corpora.
    used_name=f"cppjieba-{JIEBA_ARCHIVES['cppjieba']['commit']}-used-source.zip"
    used=source_stage/used_name
    with zipfile.ZipFile(used,"x",compression=zipfile.ZIP_DEFLATED,compresslevel=9) as z:
        for rel in sorted(set(records)|{"UPSTREAM.json"}):
            member=zipfile.ZipInfo(rel,date_time=(1980,1,1,0,0,0))
            member.compress_type=zipfile.ZIP_DEFLATED
            z.writestr(member,(vendor/rel).read_bytes())
    digest=sha(used)
    source_records.append({"component":"CppJieba and limonp (verified used source subset)",
        "archive":used_name,"sha256":digest,"url":JIEBA_ARCHIVES["cppjieba"]["url"],
        "upstreamArchives":JIEBA_ARCHIVES,"verifiedFiles":len(records)})
    return {"upstream":info,"usedSourceArchive":used_name,"usedSourceSha256":digest,
            "licenseFiles":{rel:"licenses/"+notice for rel,notice in JIEBA_LICENSES.items()},
            "limitation":JIEBA_LIMITATION}

def verify_jieba(stage,manifest):
    evidence=manifest["staticDependencies"].get("cppjieba")
    require(isinstance(evidence,dict) and evidence.get("limitation")==JIEBA_LIMITATION,
            "Missing offline segmentation provenance")
    info=json.loads((stage/"licenses/cppjieba-UPSTREAM.json").read_text(encoding="utf-8"))
    require(info==evidence["upstream"],"Segmentation provenance mismatch")
    records=jieba_inventory(info)
    jieba_runtime(stage,records)
    require(evidence["licenseFiles"]=={rel:"licenses/"+notice for rel,notice in JIEBA_LICENSES.items()},
            "Invalid segmentation license mapping")
    for rel,notice in evidence["licenseFiles"].items():
        require(sha(stage/notice)==records[rel]["sha256"],"Segmentation license mismatch")
    require(any(r.get("archive")==evidence["usedSourceArchive"] and r.get("sha256")==evidence["usedSourceSha256"]
                and r.get("upstreamArchives")==JIEBA_ARCHIVES and r.get("verifiedFiles")==len(records)
                for r in manifest["qtSources"]),"Missing verified segmentation used-source archive")
    return evidence,records

def verify_jieba_source(stage,source,manifest):
    evidence,records=verify_jieba(stage,manifest)
    with zipfile.ZipFile(io.BytesIO(source.read(evidence["usedSourceArchive"]))) as used:
        require(len(used.namelist())==len(records)+1
                and set(used.namelist())==set(records)|{"UPSTREAM.json"},
                "Invalid segmentation used-source archive inventory")
        require(json.loads(used.read("UPSTREAM.json"))==evidence["upstream"],
                "Used-source segmentation provenance mismatch")
        for rel,entry in records.items():
            require(hashlib.sha256(used.read(rel)).hexdigest()==entry["sha256"],
                    "Segmentation used source mismatch: "+rel)
        for rel,notice in evidence["licenseFiles"].items():
            require(source.read(notice)==used.read(rel),"Segmentation source asset notice mismatch")
        require(json.loads(source.read("licenses/cppjieba-UPSTREAM.json"))==evidence["upstream"],
                "Missing source asset segmentation provenance")


def dep_license(repo,build,licenses,cache,source_stage,source_records,local_audit):
    deps=build/"_deps"
    cfg={}
    for line in (build/"CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        m=re.match(r"([^:]+):[^=]+=(.*)$",line)
        if m:cfg[m[1]]=m[2]
    pins={
        "yaml-cpp":("f7320141120f720aecc4c32be25586e7da9eb978","jbeder/yaml-cpp","0.8.0","2fd3bf695ccc056835a70dd6d3046312cc1004e8338b8b5c91646918a27b7ef6"),
        "minizip-ng":("8d2488c481ca665f26a8b186ca9e3bcb79ba6e0b","zlib-ng/minizip-ng","3.0.10","a0a4e03a2ccd3b6760a9b63a38bf2bbcfbe76a1f7e9dd7ad92e49e48e29e6324"),
        "zlib":("99623ef7097352da7993ba614161fd6a311e046e","madler/zlib","1.4","f0d590dd90243a12f551ee13359bf6c634249c55b316fa2b7dbecabe7ae9a904"),
    }
    details={}
    roots={name:Path(cfg.get("FETCHCONTENT_SOURCE_DIR_"+name.upper()) or fallback)
           for name,fallback in (("yaml-cpp",deps/"yaml-cpp-src"),("minizip-ng",deps/"minizip-ng-src"),
                                 ("zlib",cfg.get("zlib_SOURCE_DIR") or deps/"minizip-ng-src/third-party/zlib"))}
    for name,root in roots.items():
        commit,repository,version,digest=pins[name]
        aname=name+"-"+commit+".tar.gz"
        url="https://codeload.github.com/"+repository+"/tar.gz/"+commit
        archive=fetch(cache,aname,url,digest)
        shutil.copy2(archive,source_stage/aname)
        source_records.append({"component":name,"version":version,"commit":commit,"archive":aname,"sha256":digest,"url":url})
        p=root/"LICENSE"
        require(p.is_file() and p.stat().st_size,f"Missing {name} license")
        shutil.copy2(p,licenses/(name+".txt"))
        evidence={"commit":commit,"version":version,"archiveSha256":digest,"licenseFile":"licenses/"+name+".txt"}
        if (root/".git").exists():
            actual=git_sha(root)
            require(actual==commit,f"Static dependency commit mismatch: {name} {actual}")
            modified=subprocess.check_output(["git","-c",f"safe.directory={root.as_posix()}","-C",str(root),
                                              "status","--porcelain","--untracked-files=no","--ignore-submodules=all"],text=True)
            require(not modified.strip(),f"Modified static dependency source: {name}")
            evidence["verification"]="clean pinned git checkout"
        else:
            require(local_audit,f"Official release requires pinned Git checkout: {name}")
            evidence["verification"]="local source archive against exact downloaded commit"
            evidence.update(compare_archive_tree(root,archive))
        details[name]=evidence
    vendor=repo/"third_party/llhttp"
    vendorinfo=json.loads((vendor/"UPSTREAM.json").read_text(encoding="utf-8"))
    require(vendorinfo["commit"]=="ef74aca5c673d6f682214a63ec9f5d23aff977f4"
            and vendorinfo["version"]=="9.5.0","Unexpected llhttp version")
    for rel,entry in vendorinfo["files"].items():
        require(sha(vendor/rel)==entry["sha256"],f"Vendor source mismatch: {rel}")
    for name in ("LICENSE","LICENSE-MIT","UPSTREAM.json"):
        shutil.copy2(vendor/name,licenses/("llhttp-"+name))
    llname="llhttp-"+vendorinfo["commit"]+".tar.gz"
    llarchive=fetch(cache,llname,vendorinfo["archive_url"],vendorinfo["archive_sha256"])
    shutil.copy2(llarchive,source_stage/llname)
    source_records.append({"component":"llhttp","version":"9.5.0","commit":vendorinfo["commit"],
                           "archive":llname,"sha256":vendorinfo["archive_sha256"],"url":vendorinfo["archive_url"]})
    details["llhttp"]=vendorinfo
    details["cppjieba"]=audit_jieba(repo,licenses.parent,licenses,cache,source_stage,source_records)
    source=repo/"src/ui/qrcodegen.cpp"
    header=source.read_text(encoding="utf-8").split("*/",1)[0]+"*/\n"
    require("Project Nayuki" in header and "MIT License" in header,"Missing qrcodegen MIT notice")
    (licenses/"qrcodegen.txt").write_text(header,encoding="utf-8")
    (source_stage/"qrcodegen").mkdir()
    shutil.copy2(source,source_stage/"qrcodegen"/source.name)
    shutil.copy2(repo/"src/ui/qrcodegen.hpp",source_stage/"qrcodegen/qrcodegen.hpp")
    details["qrcodegen"]={"source":"src/ui/qrcodegen.cpp","sourceSha256":sha(source),
                          "headerSha256":sha(repo/"src/ui/qrcodegen.hpp"),"licenseFile":"licenses/qrcodegen.txt"}
    return details

def build(a):
    repo,stage,qt,cache,builddir,redist,d3d,sourcezip=(Path(v).resolve() for v in
        (a.repo,a.stage,a.qt,a.cache,a.build,a.redist,a.d3d,a.source_zip))
    licenses=stage/"licenses"
    require(licenses.is_dir(),"Missing package license directory")
    source_records=[]; qt_files={}; qt_docs={}; blockers=[]
    qt_sbom=licenses/"qt-sbom"; qt_sbom.mkdir()
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        srcstage=Path(tmp)
        for module,(commit,name,digest) in MODULES.items():
            url=("https://codeload.github.com/qt/qtdeclarative/tar.gz/"+commit if module=="qtdeclarative"
                 else "https://download.qt.io/archive/qt/6.8/6.8.3/submodules/"+name)
            archive=fetch(cache,name,url,digest)
            info=collect_notices(archive,licenses/"qt-notices"/module,
                expected_root=(module+"-"+commit if module=="qtdeclarative" else module+"-everywhere-src-"+QT_VERSION),
                expected_tag=(None if module=="qtdeclarative" else commit))
            source_records.append({"component":module,"commit":commit,"archive":name,"sha256":digest,"url":url,**info})
            shutil.copy2(archive,srcstage/name)
            for src in (qt/"sbom").glob(f"{module}-{QT_VERSION}*.spdx*"):
                shutil.copy2(src,qt_sbom/src.name)
            j=json.loads((qt_sbom/f"{module}-{QT_VERSION}.spdx.json").read_text(encoding="utf-8"))
            root=next(p for p in j["packages"] if p["name"]==module)
            require(root["downloadLocation"].endswith("@"+commit),f"Qt SDK/source commit mismatch {module}")
            qt_docs[module]={"namespace":j["documentNamespace"],"source":root["downloadLocation"],
                             "buildConfiguration":root.get("comment",""),"compiler":next((p.get("versionInfo") for p in j["packages"] if p["name"]=="MSVC"),None)}
            require(qt_docs[module]["buildConfiguration"],f"No SDK build configuration in {module} SBOM")
            for f in j.get("files",[]):
                key=f["fileName"].removeprefix("./").lower()
                qt_files[key]=(module,f)
        require((licenses/"qt-notices/qtbase/LICENSES/LGPL-3.0-only.txt").is_file()
                and (licenses/"qt-notices/qtbase/LICENSES/GPL-3.0-only.txt").is_file(),"Missing LGPL/GPL license text")
        for name,url,digest in SOURCES:
            archive=fetch(cache,name,url,digest)
            info=collect_notices(archive,licenses/"mesa-llvm-notices"/name)
            source_records.append({"component":"Mesa/LLVM upstream reference (not asserted as patched Qt binary source)",
                                   "archive":name,"sha256":digest,"url":url,**info})
            shutil.copy2(archive,srcstage/name)
        mesa_evidence=audit_mesa(cache,qt,stage,licenses,Path(a.cmake).resolve())
        details=dep_license(repo,builddir,licenses,cache,srcstage,source_records,a.local_audit)
        shutil.copy2(repo/"docs/issue15-license.md",licenses/"RELINK-AND-SOURCE.md")
        shutil.copy2(repo/"licenses/THIRD-PARTY-NOTICES.md",licenses/"THIRD-PARTY-NOTICES.md")
        dump(licenses/"qt-sdk-build.json",qt_docs)
        shutil.copytree(licenses,srcstage/"licenses")
        dump(srcstage/"source-manifest.json",{"schema":1,"qtVersion":QT_VERSION,"sources":source_records,
             "qtSdk":qt_docs,"staticDependencies":details,"releaseBlockers":blockers,
             "mesaEvidence":mesa_evidence,
             "note":"QtDeclarative exact SDK commit differs from published 6.8.3 source archive tag cd56f4a2653c4aa84067378da61d39f12c5a4a16; exact commit archive supplied."})
        require(not blockers or a.local_audit,"Release blocked: "+"; ".join(blockers))
        with zipfile.ZipFile(sourcezip,"x",compression=zipfile.ZIP_DEFLATED,compresslevel=3) as z:
            for f in sorted(srcstage.rglob("*")):
                if f.is_file():z.write(f,f.relative_to(srcstage).as_posix())
    pe=pe_closure(stage)
    installed={}
    for f in sorted(stage.rglob("*")):
        if not f.is_file():continue
        rel=f.relative_to(stage).as_posix()
        require(not any(x in rel.lower() for x in FORBIDDEN),f"Forbidden Qt component path: {rel}")
        item={"sha256":sha(f),"bytes":f.stat().st_size}
        if rel in pe:item["imports"]=pe[rel]
        if rel=="JustDid.exe":item["component"]="JustDid plus static dependencies (see staticDependencies)"
        elif rel in ("LICENSE","README.md","qt.conf") or rel.startswith("licenses/"):item["component"]="JustDid release/notice metadata"
        elif rel.startswith("search-dictionary/"):
            name=rel.removeprefix("search-dictionary/")
            require(name in JIEBA_DICTIONARY and item["sha256"]==JIEBA_DICTIONARY[name],
                    "Unverified bundled segmentation resource: "+rel)
            item.update(component="CppJieba offline dictionary/model",sourceFile="dict/"+name,license="MIT")
        elif rel.startswith("qml/") and (repo/"src/ui"/rel).is_file() and sha(repo/"src/ui"/rel)==item["sha256"]:
            item["component"]="JustDid QML"
        elif f.name.lower() in CRT or f.name.lower()=="d3dcompiler_47.dll":
            original=d3d if f.name.lower()=="d3dcompiler_47.dll" else redist/f.name
            require(f.parent==stage and original.is_file() and sha(original)==item["sha256"],"Microsoft redistribution source mismatch: "+rel)
            item.update(component="Microsoft Windows SDK Redist" if original==d3d else "Microsoft VC143 x64 CRT redist",
                        sourceFile=original.name,redistVersion=redist.parent.parent.name if original!=d3d else "Windows Kits 10 Redist/D3D/x64",
                        license="Microsoft software license terms; not open source")
        elif rel=="opengl32sw.dll":
            item.update(component="Qt prebuilt Mesa 11.2.2/LLVM 3.6.2",sourceFile="bin/opengl32sw.dll",
                        license="MIT AND BSL-1.0 AND NCSA (additional upstream notices supplied)",
                        binaryArchive=MESA_BINARY_ARCHIVE)
        else:
            key=("bin/"+rel if "/" not in rel else rel if rel.startswith("qml/") else "plugins/"+rel)
            original=qt/key
            require(original.is_file() and sha(original)==item["sha256"],f"Unmapped or patched SDK release file: {rel}")
            if key.lower() in qt_files:
                module,sbom=qt_files[key.lower()]
                require("LGPL-3.0-only" in sbom.get("licenseConcluded",""),f"Missing LGPL option for deployed Qt file: {rel}")
                item.update(component=module,sourceFile=key,sdkSpdxId=sbom["SPDXID"],
                            sdkSpdxChecksums=sbom.get("checksums",[]),license="LGPL-3.0-only")
            else:
                require(rel.startswith(("qml/QtQuick/","qml/QtQml/","qml/Qt/labs/","qml/QML/")) and f.suffix.lower()!=".dll",
                        "SDK file missing in official SPDX inventory: "+rel)
                # Preserve the SDK file's own declared identifier if present.
                # Do not assume every resource/font/image uses the module license.
                header=f.read_bytes()[:8192].decode("utf-8",errors="replace")
                match=re.search(r"SPDX-License-Identifier:\s*([^\r\n]+)",header)
                expression=match.group(1).strip().removesuffix("*/").strip() if match else None
                item.update(component="qtdeclarative",sourceFile=key,
                            license=("LGPL-3.0-only" if expression and "LGPL-3.0-only" in expression else
                                     expression or "NOASSERTION (generated QML/resource; consult exact SDK source attributions)"),
                            sdkFileLicenseExpression=expression,sdkSpdxId=None)
        installed[rel]=item
    # Actual packaged-file SPDX inventory; upstream SBOMs are kept separately
    # with full transitive/build-only relationships. Generated manifest/SBOM
    # themselves are excluded from SPDX verification to avoid circular hashes.
    commit=git_sha(repo)
    dirty=subprocess.check_output(["git","-c",f"safe.directory={repo.as_posix()}","-C",str(repo),
                                  "status","--porcelain=v1","--untracked-files=all"],text=True).strip()
    require(a.local_audit or not dirty,"Official release checkout has uncommitted changes:\n"+dirty)
    version=re.search(r"project\s*\(\s*JustDid\s+VERSION\s+([0-9.]+)",(repo/"CMakeLists.txt").read_text(encoding="utf-8"),re.I).group(1)
    spdxfiles=[]; rels=[{"spdxElementId":"SPDXRef-DOCUMENT","relationshipType":"DESCRIBES","relatedSpdxElement":"SPDXRef-Package"}]
    sha1s=[]
    for idx,(rel,item) in enumerate(installed.items()):
        sid=f"SPDXRef-File-{idx+1}"
        sha1=hashlib.sha1((stage/rel).read_bytes()).hexdigest();sha1s.append(sha1)
        license_id="LGPL-3.0-only" if item.get("license")=="LGPL-3.0-only" else (
            "Apache-2.0" if item["component"]=="JustDid QML" else
            "MIT" if item["component"]=="CppJieba offline dictionary/model" else
            "MIT AND BSL-1.0 AND NCSA" if rel=="opengl32sw.dll" else "NOASSERTION")
        spdxfiles.append({"fileName":"./"+rel,"SPDXID":sid,
                          "checksums":[{"algorithm":"SHA1","checksumValue":sha1},{"algorithm":"SHA256","checksumValue":item["sha256"]}],
                          "licenseConcluded":license_id,"licenseInfoInFiles":["NOASSERTION"],"copyrightText":"NOASSERTION",
                          "comment":item["component"]+"; see package-manifest.json and sdkSpdxId when available"})
        rels.append({"spdxElementId":"SPDXRef-Package","relationshipType":"CONTAINS","relatedSpdxElement":sid})
    spdxrel=licenses/"package-sbom.spdx.json"
    dump(spdxrel,{"spdxVersion":"SPDX-2.3","dataLicense":"CC0-1.0","SPDXID":"SPDXRef-DOCUMENT",
                  "name":"JustDid portable Windows "+version,"documentNamespace":"https://github.com/just-did/just-did-desktop/spdx/"+str(uuid.uuid4()),
                  "creationInfo":{"created":datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                                  "creators":["Tool: JustDid release_audit.py"]},
                  "packages":[{"name":"JustDid portable Windows","SPDXID":"SPDXRef-Package","versionInfo":version,
                               "downloadLocation":"NOASSERTION","filesAnalyzed":True,
                               "packageVerificationCode":{"packageVerificationCodeValue":hashlib.sha1("".join(sorted(sha1s)).encode("ascii")).hexdigest(),
                                                          "packageVerificationCodeExcludedFiles":["./licenses/package-sbom.spdx.json","./package-manifest.json"]},
                               "licenseConcluded":"NOASSERTION","licenseDeclared":"NOASSERTION","copyrightText":"NOASSERTION"}],
                  "files":spdxfiles,"relationships":rels})
    installed[spdxrel.relative_to(stage).as_posix()]={"sha256":sha(spdxrel),"bytes":spdxrel.stat().st_size,"component":"JustDid release/notice metadata"}
    dump(stage/"package-manifest.json",{"schema":1,
         "applicationSource":{"commit":commit,"localUncommittedChanges":bool(dirty),"version":version},"qtVersion":QT_VERSION,"sourceAssetSha256":sha(sourcezip),
         "releaseReady":not blockers and not a.local_audit,"localAuditOnly":a.local_audit,"releaseBlockers":blockers,"sourceAsset":sourcezip.name,
         "mesaEvidence":mesa_evidence,
         "staticDependencies":details,"qtSources":source_records,"files":installed})
    print(f"Audited {len(installed)} files / {len(pe)} PE images. Release-ready: {not blockers and not a.local_audit}")

def verify(a):
    stage=Path(a.stage)
    data=json.loads((stage/"package-manifest.json").read_text(encoding="utf-8"))
    require(data.get("schema")==1,"Unknown package manifest schema")
    verify_mesa(stage,data)
    verify_jieba(stage,data)
    require(a.local_audit or (data.get("releaseReady") and data.get("localAuditOnly") is False and not data["applicationSource"]["localUncommittedChanges"]),"Package not approved by release gate (local audit or dirty source)")
    actual={p.relative_to(stage).as_posix():p for p in stage.rglob("*") if p.is_file() and p.relative_to(stage).as_posix()!="package-manifest.json"}
    require(set(actual)==set(data["files"]),"Package inventory mismatch")
    for rel,p in actual.items():
        entry=data["files"][rel]
        require(p.stat().st_size==entry["bytes"] and sha(p)==entry["sha256"],"Package file mismatch "+rel)
    require(pe_closure(stage)=={rel:item["imports"] for rel,item in data["files"].items() if "imports" in item},"PE inventory mismatch")
    if a.source_zip:
        source=Path(a.source_zip)
        require(sha(source)==data["sourceAssetSha256"],"Corresponding-source asset checksum mismatch")
        with zipfile.ZipFile(source) as z:
            inner=json.loads(z.read("source-manifest.json"))
            require(inner["sources"]==data["qtSources"] and inner["releaseBlockers"]==data["releaseBlockers"] and inner["mesaEvidence"]==data["mesaEvidence"],
                    "Corresponding-source manifest mismatch")
            require(inner["staticDependencies"]==data["staticDependencies"],
                    "Corresponding-source static dependency evidence mismatch")
            verify_jieba_source(stage,z,data)
            pinned={name:digest for name,_,digest in SOURCES}
            pinned.update({name:digest for _,name,digest in MODULES.values()})
            for name,digest in pinned.items():
                require(any(r.get("archive")==name and r.get("sha256")==digest for r in inner["sources"]),"Missing pinned source archive "+name)
            for rel,digest in MESA_NOTICE_HASHES.items():
                require(hashlib.sha256(z.read(rel)).hexdigest()==digest,"Source asset Mesa notice mismatch "+rel)
            for record in inner["sources"]:
                h=hashlib.sha256()
                with z.open(record["archive"]) as f:
                    for block in iter(lambda:f.read(1024*1024),b""):h.update(block)
                require(h.hexdigest()==record["sha256"],"Corresponding-source archive mismatch "+record["archive"])
    print(f"Verified {len(actual)} package files.")

if __name__=="__main__":
    parser=argparse.ArgumentParser()
    sub=parser.add_subparsers(dest="cmd",required=True)
    b=sub.add_parser("build")
    for opt in ("repo","stage","qt","cache","build","redist","d3d","source-zip","cmake"):b.add_argument("--"+opt,required=True)
    b.add_argument("--local-audit",action="store_true")
    v=sub.add_parser("verify");v.add_argument("--stage",required=True);v.add_argument("--source-zip");v.add_argument("--local-audit",action="store_true")
    args=parser.parse_args()
    (build if args.cmd=="build" else verify)(args)
