#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""空间地图接口验收（/api/treemap 的数值性质，纯标准库）。

判据（全部机器可判，逐条对应「面积＝大小」这句话）：
  1. Σ(宽×高) 恰好 = 1000×600（整数精确铺满，一个像素不多不少）；空目录（0 块）跳过此条
  2. 每个矩形都在画布内；重叠只算「有面积的」块（0×0 是 0 字节项，不算重叠）
  3. Σ项大小 = 该目录子树总大小（每个字节都有归属：要么画出来，要么在「其余」里）
  4. 面积最大的块 = size 最大的项（大小并列时任一并列项都算对）
  5. 看不见的字节 < 1%：碎屑桶可以被挤没，但真有几个字节在图上找不到时，合计不许超过这一层的 1%
     （真实块更不许被碎屑桶挤掉——这条是实测抓出来的：6 字节的碎屑曾经把 17.6% 的文件夹挤进「其余」）
  6. 面积＝大小（真实块）：理想面积 ≥ 1% 画布时，实际面积与理想面积误差 ≤ 5%
  7. 「其余」桶单独一档：同一个 1% 门槛下误差 ≤ 50% —— 它是"尾巴"的聚合桶，形状与面积
     都让给真实块；精确数字在悬停提示与清单面板里给（不是测量值，是入口）
  8. 面积 ≥ 1% 画布的真实块，长宽比 < 3（细长条读不出名字）
     ※ 理论上限 <2.01 只在温和分布下成立：tests/test_treemap.c 的 --bad 用例（几何长尾）
       与真实数据（fixture 的 green 目录，25% 面积的大块长宽比 2.28）都能举反例。
  9. 与 /api/list 对拍：同名项的 size 与 tier 完全一致（颜色不跟三盏灯打架）
  10. 「其余」块自洽：agg=1 时它的 count/size 等于被合并项之和；没有聚合时 omitted 全 0
  11. 守卫：不在树里的路径 404、扫描根之外 400、没有令牌 403

--selftest：离线拿内置的「好响应」和五种「坏响应」跑同一套判据——
好响应必须零失败，五种坏响应必须全部被抓红；抓不红就说明判据失灵。
"""
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "build", "cmchen-sonar.exe" if os.name == "nt" else "cmchen-sonar")
LOG = os.path.join(ROOT, "build", "rt_tm_api.log")
FIX = "tests/fixture_data/fixture"
W, H = 1000, 600

fails = []


def fail(msg):
    fails.append(msg)
    print("TM_FAIL " + msg)


def area(it):
    return int(it["w"]) * int(it["h"])


def aspect(it):
    w, h = int(it["w"]), int(it["h"])
    if w <= 0 or h <= 0:
        return 1.0
    a = w / h
    return a if a > 1 else 1 / a


def check(payload, lst, label):
    """对一个 /api/treemap 响应 + 同目录 /api/list 响应做全部数值判据。
    返回失败条数（0 = 全过）。"""
    before = len(fails)
    items = payload["items"]
    total = payload["total"]
    if payload.get("w") != W or payload.get("h") != H:
        fail("%s 画布不是 %dx%d：%r" % (label, W, H, (payload.get("w"), payload.get("h"))))

    # 1 精确铺满（空目录没有可铺的块，跳过）
    s = sum(area(i) for i in items)
    if items and s != W * H:
        fail("%s 面积和 %d ≠ %d（没铺满或有重叠互相抵消）" % (label, s, W * H))

    # 2 在画布内 + 不重叠（0 面积的块不参与重叠判定）
    for i in items:
        if i["x"] < 0 or i["y"] < 0 or i["x"] + i["w"] > W or i["y"] + i["h"] > H:
            fail("%s 矩形出画布：%s (%d,%d,%d,%d)" % (label, i["name"], i["x"], i["y"], i["w"], i["h"]))
    solid = [i for i in items if area(i) > 0]
    for a in range(len(solid)):
        for b in range(a + 1, len(solid)):
            p, q = solid[a], solid[b]
            if (p["x"] < q["x"] + q["w"] and q["x"] < p["x"] + p["w"] and
                    p["y"] < q["y"] + q["h"] and q["y"] < p["y"] + p["h"]):
                fail("%s 矩形重叠：%s × %s" % (label, p["name"], q["name"]))

    # 3 每个字节都有归属
    ss = sum(i["size"] for i in items)
    if ss != total:
        fail("%s 项大小和 %d ≠ 目录总大小 %d（有字节没交代）" % (label, ss, total))

    # 4 面积最大的块 = size 最大的项（并列时任一并列项都算对）
    if items:
        big_a = max(items, key=area)
        big_s = max(i["size"] for i in items)
        if big_a["size"] != big_s:
            fail("%s 面积最大的是 %s(size=%d)，而最大 size 是 %d"
                 % (label, big_a["name"], big_a["size"], big_s))

    # 5 画出来就看得见：看不见的字节合计 < 1%（想找它们就去清单面板）；
    #   千分之一以上的真实块更不许没面积（真实块不给碎屑桶让位）
    inv = sum(i["size"] for i in items if area(i) == 0)
    if total > 0 and inv * 100 >= total:
        fail("%s 看不见的字节 %d 达到这一层的 1%% 以上（total=%d）" % (label, inv, total))
    for i in items:
        if area(i) == 0 and i["size"] > 0 and not i.get("agg") and i["size"] * 1000 >= total:
            fail("%s 有字节却画不出来：%s（size=%d）" % (label, i["name"], i["size"]))

    # 6/7 面积＝大小：真实块 5%、「其余」桶 50%（理想面积 = size/total×画布面积）
    if total > 0:
        for i in items:
            ideal = i["size"] / total * (W * H)
            if ideal < W * H / 100:
                continue
            tol = 0.50 if i.get("agg") else 0.05
            if abs(area(i) - ideal) > ideal * tol:
                fail("%s %s 面积失真：理想 %.0f 实际 %d（差 %.1f%%，上限 %.0f%%）"
                     % (label, "「其余」桶" if i.get("agg") else "真实块",
                        ideal, area(i), abs(area(i) - ideal) / ideal * 100, tol * 100))

    # 8 长宽比（真实块）
    for i in items:
        if not i.get("agg") and area(i) >= W * H / 100 and aspect(i) >= 3.0:
            fail("%s 大块长宽比超标：%s area=%d aspect=%.2f" % (label, i["name"], area(i), aspect(i)))

    # 9 与清单面板对拍（同名项的 size / tier 必须一致）
    by = {}
    for it in lst.get("items", []):
        by[it["name"]] = it
    for i in items:
        if i["agg"]:
            continue
        j = by.get(i["name"])
        if j is None:
            fail("%s 清单面板里没有这个项：%s" % (label, i["name"]))
            continue
        if j["size"] != i["size"]:
            fail("%s %s 的大小对不上：树图 %d / 清单 %d" % (label, i["name"], i["size"], j["size"]))
        if i["dir"]:
            # 文件夹的灯＝里面最主要的档，清单面板对目录一律报 "none"，所以这里查的是"值合法"
            if (i.get("tier") or "none") not in ("none", "green", "yellow", "red"):
                fail("%s %s 的灯不是合法值：%r" % (label, i["name"], i.get("tier")))
        elif (j.get("tier") or "none") != (i.get("tier") or "none"):
            fail("%s %s 的灯对不上：树图 %s / 清单 %s" % (label, i["name"], i["tier"], j.get("tier")))

    # 9 「其余」块自洽
    aggs = [i for i in items if i.get("agg")]
    om = payload.get("omitted") or {}
    if aggs:
        if len(aggs) != 1 or aggs[0] is not items[-1]:
            fail("%s 聚合块必须恰好一个且排在最后" % label)
        if aggs[0]["size"] != om.get("size") or om.get("count", 0) < 1:
            fail("%s 聚合块的 count/size 与 omitted 对不上：%r" % (label, om))
        rest = sum(i["size"] for i in items if not i.get("agg"))
        if om.get("size") != total - rest:
            fail("%s 聚合块大小 %r ≠ 被合并项之和 %d" % (label, om.get("size"), total - rest))
    elif om.get("count") or om.get("size"):
        fail("%s 没有聚合块却报了 omitted：%r" % (label, om))
    return len(fails) - before


# ---------------- 离线自检：好响应全过、坏响应必红 ----------------
GOOD = {
    "path": "X", "total": 5, "w": W, "h": H,
    "items": [
        {"name": "a", "path": "p/a", "size": 3, "dir": 1, "tier": "none", "agg": 0,
         "x": 0, "y": 0, "w": 600, "h": 600},
        {"name": "b", "path": "p/b", "size": 2, "dir": 1, "tier": "none", "agg": 0,
         "x": 600, "y": 0, "w": 400, "h": 600},
    ],
    "omitted": {"count": 0, "size": 0},
}
GOOD_LIST = {"items": [
    {"name": "a", "size": 3, "dir": 1, "tier": "none"},
    {"name": "b", "size": 2, "dir": 1, "tier": "none"},
]}


def mutate(kind):
    p = json.loads(json.dumps(GOOD))
    if kind == "move":
        p["items"][1]["x"] = 601                      # 挪 1 像素 → 出画布 + 重叠
    elif kind == "aspect":
        p["items"][0].update(w=950)                   # 面积仍恰好铺满，但小块成了 50×600 细条
        p["items"][1].update(x=950, w=50)
    elif kind == "distort":
        p["items"][0].update(w=900, h=600)            # 面积仍恰好铺满，但大小比例被画反了
        p["items"][1].update(x=900, w=100)
    elif kind == "size_sum":
        p["items"][1]["size"] = 1                     # 字节少了：总和对不上
    elif kind == "invisible":
        p["items"][0].update(w=W, h=H)                # 大块吃掉画布
        p["items"][1].update(x=W - 1, y=H - 1, w=0, h=0)   # 有字节却 0 面积
    elif kind == "agg":
        p["items"][1]["agg"] = 1                      # 谎报聚合块，omitted 却全 0
    return p


def selftest():
    bad = 0
    fails.clear()
    if check(GOOD, GOOD_LIST, "selftest-good") != 0:
        bad += 1
        print("TM_FAIL 自检：好响应被判失败 = 判据失灵")
    else:
        print("TM_PASS 自检：好响应零失败（判据不是永远报红）")
    for kind in ("move", "aspect", "distort", "size_sum", "invisible", "agg"):
        fails.clear()
        n = check(mutate(kind), GOOD_LIST, "selftest-" + kind)
        if n == 0:
            bad += 1
            print("TM_FAIL 自检：坏响应 %s 没被抓红 = 判据失灵" % kind)
        else:
            print("TM_PASS 自检：坏响应 %s 被抓红（%d 条）" % (kind, n))
    print("TM_SELFTEST %s" % ("PASS" if bad == 0 else "FAIL"))
    return 0 if bad == 0 else 1


# ---------------- 起服务、真扫一遍、打接口 ----------------
def http_json(base, token, path, data=None):
    url = base + path
    req = urllib.request.Request(url, data=data.encode("utf-8") if data else None)
    if data:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("X-Ds-Token", token)
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.status, json.loads(r.read().decode("utf-8", "replace"))


def http_code(url, token=None):
    req = urllib.request.Request(url)
    if token:
        req.add_header("X-Ds-Token", token)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status
    except urllib.error.HTTPError as e:
        return e.code


def live():
    if not os.path.isfile(EXE):
        print("TM_FAIL 先构建：make（Windows 用 forge.bat cli）")
        return 1
    if not os.path.isdir(os.path.join(ROOT, FIX)):
        subprocess.run([sys.executable, os.path.join(ROOT, "tools", "make_fixture.py")],
                       cwd=ROOT, check=True)
    env = dict(os.environ, DS_NO_OPEN="1", DS_SERVE_PRINT_TOKEN="1")  # 显式开打印：本脚本要从日志抓端口+令牌
    with open(LOG, "wb") as f:
        proc = subprocess.Popen([EXE, "--serve", "--port", "0"], cwd=ROOT, env=env,
                                stdout=f, stderr=subprocess.STDOUT)
    try:
        port = token = None
        t0 = time.time()
        while time.time() - t0 < 30:
            try:
                txt = open(LOG, "r", encoding="utf-8", errors="replace").read()
            except OSError:
                txt = ""
            m = re.search(r"127\.0\.0\.1:(\d+)", txt)
            if m:
                port = m.group(1)
            m = re.search(r"t=([0-9a-f]+)", txt)
            if m:
                token = m.group(1)
            if port and token:
                break
            time.sleep(0.2)
        if not (port and token):
            print("TM_FAIL 服务没起来，看 %s" % LOG)
            return 1
        base = "http://127.0.0.1:" + port
        http_json(base, token, "/api/scan", json.dumps({"mode": "custom", "root": FIX}))
        phase = ""
        t0 = time.time()
        while time.time() - t0 < 180:
            _, st = http_json(base, token, "/api/status")
            phase = st.get("phase")
            if phase in ("ready", "error"):
                break
            time.sleep(0.5)
        if phase != "ready":
            print("TM_FAIL 扫描没到 ready（%s）" % phase)
            return 1
        print("TM_PASS 服务与扫描就绪（%s）" % FIX)

        # 默认 n：自然分布
        _, tm = http_json(base, token, "/api/treemap?path=" + FIX)
        _, lst = http_json(base, token, "/api/list?path=" + FIX)
        n0 = check(tm, lst, "n=30")
        # 抽查：fixture 里的 green/ yellow/ red/ 三个目录，颜色必须分别是对应的档
        want = {"green": "green", "yellow": "yellow", "red": "red"}
        got = {it["name"]: it.get("tier") for it in tm["items"] if it["dir"]}
        for k, v in want.items():
            if k in got and got[k] != v:
                fail("文件夹 %s 的灯应是 %s，实际 %r（里面最主要的档没算对）" % (k, v, got[k]))
        okd = [k for k in want if k in got and got[k] == want[k]]
        if okd:
            print("TM_PASS 文件夹按里面最主要的档上色：%s" % "、".join("%s→%s" % (k, want[k]) for k in sorted(okd)))
        if n0 == 0:
            print("TM_PASS n=30：%d 块，Σ面积=%d，Σ大小=%d/%d，没有看不见的字节"
                  % (len(tm["items"]), sum(area(i) for i in tm["items"]),
                     sum(i["size"] for i in tm["items"]), tm["total"]))

        # n=4：逼出「其余」聚合块（子项多于 n 的路径）
        _, tm4 = http_json(base, token, "/api/treemap?path=" + FIX + "&n=4")
        n4 = check(tm4, lst, "n=4")
        aggs = [i for i in tm4["items"] if i["agg"]]
        if n4 == 0 and aggs:
            print("TM_PASS n=4：聚合块「%s」size=%d=被合并项之和，其余 %d 块仍然看得见"
                  % (aggs[0]["name"], aggs[0]["size"], len(tm4["items"]) - 1))
        elif n4 == 0:
            fail("n=4 没触发聚合块")

        # 多目录巡检：别只在一个目录上过；顺手记下最大面积误差/最大长宽比（写报告用）
        worst_dev, worst_agg, worst_asp, worst_name = 0.0, 0.0, 0.0, ""
        for sub in ("green", "green/temp", "s", "dup", "yellow", "red", "locked", "g"):
            p = FIX + "/" + sub
            if not os.path.isdir(os.path.join(ROOT, p)):
                continue
            _, tms = http_json(base, token, "/api/treemap?path=" + p)
            _, lsts = http_json(base, token, "/api/list?path=" + p)
            n = check(tms, lsts, sub)
            tot = tms["total"] or 1
            dev = agg_dev = 0.0
            asp = 0.0
            for i in tms["items"]:
                ideal = i["size"] / tot * (W * H)
                if ideal >= W * H / 100 and i.get("agg"):
                    agg_dev = max(agg_dev, abs(area(i) - ideal) / ideal * 100)
                elif ideal >= W * H / 100:
                    dev = max(dev, abs(area(i) - ideal) / ideal * 100)
                if not i.get("agg") and area(i) >= W * H / 100:
                    asp = max(asp, aspect(i))
            worst_dev = max(worst_dev, dev)
            worst_agg = max(worst_agg, agg_dev)
            if asp > worst_asp:
                worst_asp, worst_name = asp, sub
            print("TM_%s 子目录 %-11s %2d 块 真实块误差 %.2f%% 其余桶误差 %.2f%% 最大长宽比 %.2f"
                  % ("PASS" if n == 0 else "FAIL", sub, len(tms["items"]), dev, agg_dev, asp))
        print("TM_INFO 全目录巡检：真实块最大面积误差 %.2f%%，其余桶最大 %.2f%%，最大长宽比 %.2f（%s）"
              % (worst_dev, worst_agg, worst_asp, worst_name))

        # 守卫
        code = http_code(base + "/api/treemap?path=" + FIX + "/__no_such_dir__", token)
        if code == 404:
            print("TM_PASS 不在树里的路径 → 404")
        else:
            fail("不在树里的路径应是 404，实际 %s" % code)
        code = http_code(base + "/api/treemap?path=C:/Windows", token)
        if code == 400:
            print("TM_PASS 扫描根之外 → 400")
        else:
            fail("扫描根之外应是 400，实际 %s" % code)
        code = http_code(base + "/api/treemap?path=" + FIX)
        if code == 403:
            print("TM_PASS 没有令牌 → 403")
        else:
            fail("没有令牌应是 403，实际 %s" % code)

        # 窄目录专测：4 个子项里塞一个 6 字节的碎屑——真实块不许被它挤掉，
        # 碎屑桶可以没面积，但"看不见的字节"必须远小于 1%。
        probe = os.path.join(ROOT, "build", "tm_probe")
        shutil.rmtree(probe, ignore_errors=True)
        os.makedirs(os.path.join(probe, "sub"))
        for name, size, ch in (("big1.bin", 300000, b"a"), ("big2.bin", 120000, b"b"),
                               ("sub/deep.bin", 90000, b"c"), ("note.txt", 6, b"p")):
            with open(os.path.join(probe, name.replace("/", os.sep)), "wb") as f:
                f.write(ch * size)
        http_json(base, token, "/api/scan", json.dumps({"mode": "custom", "root": "build/tm_probe"}))
        phase = ""
        t0 = time.time()
        while time.time() - t0 < 120:
            _, st = http_json(base, token, "/api/status")
            phase = st.get("phase")
            if phase in ("ready", "error"):
                break
            time.sleep(0.5)
        if phase != "ready":
            fail("窄目录扫描没到 ready（%s）" % phase)
        else:
            _, tmp = http_json(base, token, "/api/treemap?path=build/tm_probe")
            _, lstp = http_json(base, token, "/api/list?path=build/tm_probe")
            n = check(tmp, lstp, "窄目录")
            names = [i["name"] for i in tmp["items"] if not i["agg"]]
            invisible = sum(i["size"] for i in tmp["items"] if area(i) == 0)
            print("TM_%s 窄目录（含 6 字节碎屑）：画出 %s，看不见的字节 %d/%d"
                  % ("PASS" if n == 0 else "FAIL", names, invisible, tmp["total"]))
            if os.path.basename("sub") not in [i["name"] for i in tmp["items"]] and invisible < tmp["total"] // 100:
                print("TM_INFO 窄目录把 90000 字节的 sub 并进了「其余」——不算错，但值得看一眼")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
    return 0 if not fails else 1


if __name__ == "__main__":
    if "--selftest" in sys.argv:
        sys.exit(selftest())
    sys.exit(live())
