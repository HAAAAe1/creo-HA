# -*- coding: utf-8 -*-
"""校验 toolkitribbonui.rbn 的结构完整性。

加按钮时最容易踩的坑（按踩坑次数排序）：
  1. 漏了 `N containerChildrenArray ` 这一层 —— 后一个按钮会顶掉前一个；
  2. 加了按钮但忘了把组上的 `containerChildrenArray [N]` 计数 +1
     —— Creo 按声明数量解析，多出来的按钮【静默丢弃】，界面上就是没加。
  3. 图标 / 消息缺失 —— 按钮显示为空白或整块不显示。

本脚本把三类问题一次报出来。用法：
    python 开发资料/tools/check_rbn.py            # 用默认路径
    python 开发资料/tools/check_rbn.py <rbn路径>

退出码：0 全通过；1 有问题。
"""
import io
import os
import re
import sys

DEFAULT_RBN = r"D:\H\text\ribbon\toolkitribbonui.rbn"
RES_DIR = r"D:\H\text\resource"
MSG_FILES = [r"D:\H\text\chinese_cn\h_msg.txt", r"D:\H\text\usascii\h_msg.txt"]


def level(line):
    m = re.match(r"^(\d+) ", line)
    return int(m.group(1)) if m else 0


def main(path):
    if not os.path.isfile(path):
        print("找不到 rbn: %s" % path)
        return 1
    raw_bytes = open(path, "rb").read()
    lines = io.open(path, encoding="utf-8", errors="replace").read().split("\n")

    problems = []

    # ---- 0. 文件头必须是 #UGC:2 开头，绝不能有 BOM ----
    # 踩坑：用 Python 写回时加了 utf-8-sig 的 BOM，Creo 认不出 #UGC 头，
    # 整份 rbn 被忽略 —— 日志照样报 ProRibbonDefinitionfileLoad OK，
    # 但自定义页签（HA）整个不见了。
    if raw_bytes[:3] == b"\xef\xbb\xbf":
        problems.append("文件开头有 UTF-8 BOM —— Creo 会整份忽略，必须去掉")
    elif not raw_bytes.startswith(b"#UGC:"):
        problems.append("文件不是以 #UGC: 开头（实际：%r）" % raw_bytes[:12])

    # ---- 1. 容器声明计数 vs 实际子项 ----
    for i, line in enumerate(lines):
        m = re.match(r"^(\d+) containerChildrenArray \[(\d+)\]", line)
        if not m:
            continue
        lv0, declared = int(m.group(1)), int(m.group(2))
        actual, j = 0, i + 1
        while j < len(lines):
            if not lines[j].strip():
                j += 1
                continue
            lv = level(lines[j])
            if lv <= lv0:
                break
            if lv == lv0 + 1 and ("ChildUnion" in lines[j]
                                  or "containerChildrenArray" in lines[j]):
                actual += 1
            j += 1
        if actual != declared:
            # 往上找所属组名，方便定位
            owner = ""
            for k in range(i - 1, max(i - 12, -1), -1):
                mm = re.match(r"^\d+ mName (\S+)", lines[k])
                if mm:
                    owner = mm.group(1)
                    break
            problems.append("行%-6d 声明[%d] 实际[%d] 差%+d  <%s>"
                            % (i + 1, declared, actual, actual - declared, owner))

    # ---- 2. 每个 ChildUnion(RbnDBCommand/RbnDBGroupRef) 下面必须紧跟 mName ----
    # 只查计数是不够的：插入组引用时曾漏掉 mName/mType，计数刚好对上、
    # 解析却把两个组合并成一个，界面上就是整块不显示。
    for i, line in enumerate(lines):
        if ("ChildUnion(RbnDBCommand)" not in line
                and "ChildUnion(RbnDBGroupRef)" not in line):
            continue
        nxt = lines[i + 1] if i + 1 < len(lines) else ""
        if not re.match(r"^\d+ mName \S+", nxt):
            problems.append("行%-6d ChildUnion 后面没跟 mName：%r" % (i + 1, nxt))

    # ---- 3. 命令名 -> 图标 / 消息是否齐 ----
    cmds = []
    for i, line in enumerate(lines):
        m = re.match(r"^\d+ mName (H_\w+)$", line)
        if m:
            cmds.append((i + 1, m.group(1)))

    msgs = ""
    for f in MSG_FILES:
        if os.path.isfile(f):
            msgs += io.open(f, encoding="utf-8", errors="replace").read()

    notes = []
    for ln, name in cmds:
        # 图标名不一定等于命令名（很多按钮复用 Creo 内置图标，或在
        # CMD_ICONS 表里换名字），所以这里只作提示，不算失败。
        icon = os.path.join(RES_DIR, "h_%s.png" % name[2:].lower())
        if not os.path.isfile(icon):
            notes.append("行%-6d %-22s 没有同名图标（可能复用内置，确认一下）"
                         % (ln, name))
        # 消息缺失才是硬错：Creo 找不到标签就会把按钮丢掉
        if name not in msgs:
            problems.append("行%-6d %-22s 消息文件里没有这个命令名" % (ln, name))

    # ---- 4. 页签里引用的组必须有定义 ----
    defs = set()
    for i, line in enumerate(lines):
        if line.strip().endswith("RbnDBInheritContainer"):
            nxt = lines[i + 1] if i + 1 < len(lines) else ""
            m = re.match(r"^\d+ mName (\S+)", nxt)
            if m:
                defs.add(m.group(1))
    refs = []
    for i, line in enumerate(lines):
        if "ChildUnion(RbnDBGroupRef)" in line:
            nxt = lines[i + 1] if i + 1 < len(lines) else ""
            m = re.match(r"^\d+ mName (\S+)", nxt)
            if m:
                refs.append(m.group(1))
    for r in sorted(set(refs) - defs):
        problems.append("页签引用了未定义的组：%s" % r)

    # ---- 5. 命令必须在 DLL 里真实存在 ----
    # 踩坑（2026-11-25）：rbn 里加了 H_AlignHorz / H_AlignBalloonH，但忘了部署
    # 新 DLL。Creo 找不到命令时【静默丢弃】这两个按钮，界面上只剩老的三个人，
    # 看上去就像"rbn 没改"。这里只提示不算失败：刚改完 rbn 还没编译时属于正常。
    dll = r"D:\H\H.dll"
    if os.path.isfile(dll):
        try:
            # cmds 里存的是 (行号, 命令名) 二元组，这里只要名字
            names = [n for _, n in cmds]
            bin_ = open(dll, "rb").read()
            absent = [c for c in sorted(set(names))
                      if bin_.count(c.encode("utf-8")) == 0]
            for c in absent:
                notes.append("命令 %s 不在 %s 里 —— 按钮会被 Creo 静默丢弃，先部署新 DLL"
                             % (c, dll))
            print("DLL 校验：%d 个命令，缺 %d 个" % (len(set(names)), len(absent)))
        except Exception as e:
            notes.append("读 DLL 失败：%r" % e)

    # ---- 输出 ----
    total = len(re.findall(r"ChildUnion\(RbnDBCommand\)", "\n".join(lines)))
    print("rbn: %s" % path)
    print("RbnDBCommand 声明 %d 个，mName 出现 %d 处" % (total, len(cmds)))
    print("组定义 %d 个，页签引用 %d 处" % (len(defs), len(refs)))
    if problems:
        print("\n发现 %d 个问题：" % len(problems))
        for p in problems:
            print("  " + p)
        return 1
    print("结构校验通过。")
    if notes:
        print("（%d 条图标提示，不影响显示）" % len(notes))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else DEFAULT_RBN))
