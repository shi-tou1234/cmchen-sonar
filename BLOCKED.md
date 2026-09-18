# BLOCKED（待裁决清单）

## [交付勘误，供领导知悉] T7 冻结登记曾写错一个指纹（已实测更正）
- T7 提交时 PROGRESS 里 test_snap_check.py 的 sha256 写成未经实测的值（0a0c…），T8 终检实测 2d0d7f5e…并更正。
- 卷子本身未动过（`git diff HEAD` = 0，证据在 PROGRESS 更正记录里）。

## [环境事实不符，已用等价途径解锁] 任务书「现状」第 2 条：回收站里的 raylib 5.5 库已不存在

- 任务书写 `D:\$RECYCLE.BIN\...\$R7DAX95\third_party\raylib\` 有 include 与 libraylib.a；实测（2026-09-18 20:3x）该 SID 目录里只剩 5 个无关 .sys 残留与 `$IY6LQ1C`，`$R7DAX95` 整个目录已被清理（台球工程在回收站里已被清空）。
- 处置：从 raylib 官方 GitHub Release `5.5` 标签下载 `raylib-5.5_win64_mingw-w64.zip`（API 实测 HTTP 200，资产大小 1,691,618 字节），解出 include/ 与 lib/libraylib.a 放入 `third_party/raylib/`——**同版本、同编译器系（mingw-w64 gcc）、官方签名渠道**。解锁依据：任务书允许 curl --ssl-no-revoke 取 GitHub raw/release 资产；未新增第三方依赖，版本与任务书指定完全一致。
- 请领导裁决：认可此替代来源（回收站路径这条现状已永久失效）。

## 其余：暂无
