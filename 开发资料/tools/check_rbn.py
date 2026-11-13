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
    lines = io.open(path, encoding="utf-8", errors="replace").read().split("\n")

    problems = []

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

    # ---- 2. 每个 ChildUnion(RbnDBCommand) 下面必须有 mName ----
    for i, line in enumerate(lines):
        if "ChildUnion(RbnDBCommand)" not in line:
            continue
        lv0 = level(line)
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

    # ---- 输出 ----
    total = len(re.findall(r"ChildUnion\(RbnDBCommand\)", "\n".join(lines)))
    print("rbn: %s" % path)
    print("RbnDBCommand 声明 %d 个，mName 出现 %d 处" % (total, len(cmds)))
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
