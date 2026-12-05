# SakuraPod 小说阅读器与系统 UI BUG 修复总结报告（2026-12-05）

本报告汇总 2026-12-05 当天排查并修复的崩溃、性能、功能与 UI 一致性问题，说明每个问题的日志现象、根因定位、修复方案、涉及文件及真机验证结果。

---

## 目录

1. [无 WiFi / 离开页面时打开小说 App 崩溃](#1-无-wifi--离开页面时打开小说-app-崩溃)
2. [打开书籍目录崩溃](#2-打开书籍目录崩溃)
3. [瀑布流快速下滑崩溃（Core 0 `spi_bus_lock_bg_exit`）](#3-瀑布流快速下滑崩溃core-0-spi_bus_lock_bg_exit)
4. [抽屉与子页面交叉返回偶发崩溃（`Load address misaligned`）](#4-抽屉与子页面交叉返回偶发崩溃load-address-misaligned)
5. [分片搜索过程结果反复消失与再现（PSRAM 峰值 OOM）](#5-分片搜索过程结果反复消失与再现psram-峰值-oom)
6. [目录章节标题全部缺失（仅显示“第 X 章”）](#6-目录章节标题全部缺失仅显示第-x-章)
7. [目录滑动卡顿及列表 UI 统一（对齐音乐 App 虚拟列表）](#7-目录滑动卡顿及列表-ui-统一对齐音乐-app-虚拟列表)
8. [阅读交互体验与进度问题修复](#8-阅读交互体验与进度问题修复)
9. [真机测试与最终固件构建记录](#9-真机测试与最终固件构建记录)

---

## 1. 无 WiFi / 离开页面时打开小说 App 崩溃

- **日志来源**：`logs/无wifi打开小说app崩溃.log`
- **现象**：无 WiFi 时打开小说 App 必现崩溃（`Guru Meditation Error: Core 1 panic'ed (Load access fault)`, `MTVAL: 0x72657464`）；有网络环境下快速切换页面时也有概率触发。
- **根因分析**：
  1. **离线路径未拦截网络请求**：部分详情/目录/正文/封面请求在无 WiFi 时仍继续触发网络分支，无法直接平滑回退到 SD 卡本地缓存，或返回后在已失效上下文中继续执行。
  2. **异步后台任务与 LVGL 页面销毁竞态（Use-After-Free）**：封面解码任务（`novel_cov`）、详情拉取任务（`novel_dtl`）、阅读加载任务（`novel_rd`）以及书架返回重刷逻辑，在页面快速退出、`lv_obj_delete_async()` 释放控件后，后台回调通过 `lv_async_call` 投递到 LVGL 线程时仍直接读写已释放的 `lv_obj_t *` 或页面上下文指针。
  3. **跨任务封面解码线程安全问题**：`cover_jpeg_decode()` 在多任务并发调用及渐进式 JPEG 回退路径缺少串行保护，释放像素内存时与 `heap_caps` 分配路径不一致。
- **解决方法**：
  - **上下文引用计数与生命周期守卫**：
    - 封面异步绑定引入带互斥锁 `s_cov_lock` 和引用计数的 `cover_bind_t` 及 `LV_EVENT_DELETE` 回调 `cover_obj_delete_cb()`（[app_novel.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L77-L260)），对象删除时置 `alive = false` 并安全释放 `dsc`，后台回流 `apply_cover_async()` 校验 `alive && req_id` 后再更新图片。
    - 详情页 `detail_ctx_t`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L445-L621)）与阅读页 `reader_ctx_t`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L879-L1212)）统一改为 `s_detail_lock` / `s_reader_lock` + `ref_cnt` + `destroyed` + `gen`（代际号）管理，销毁后延迟到所有后台任务与 `lv_async_call` 引用归零再释放。
  - **离线缓存优先与降级提示**：
    - `novel_cache_load_toc()` 与 `novel_cache_load_chapter()` 优先读取 `/sdcard/novel/<book_id>/` 本地缓存（[novel_cache.c](file:///home/sakura/sakura-pod/main/core/storage/novel_cache.c#L465-L648)）；离线未命中章节时通过 `net_infra_get_status()` 检测联网状态，在 UI 给出“章节未缓存，请联网后阅读”提示，避免空指针或异常请求。
  - **封面解码串行保护与渐进式解码**：
    - 在 [cover_jpeg.c](file:///home/sakura/sakura-pod/main/core/image/cover_jpeg.c#L38-L65) 新增 `s_decode_lock` 串行化解码、`cover_decode_stbi()` 支持渐进式 JPEG 兜底，并将 `cover_jpeg_free()` 统一改用 `heap_caps_free()`（[cover_jpeg.c](file:///home/sakura/sakura-pod/main/core/image/cover_jpeg.c#L494)）。

---

## 2. 打开书籍目录崩溃

- **日志来源**：`logs/打开书籍目录崩溃.log`
- **现象**：打开包含较多章节（数百至上千章）的书籍目录时偶发 `Core 1 panic'ed (Load access fault)`（`MTVAL: 0x00000184`）。
- **根因分析**：
  - 原目录弹窗在打开时一次性为全部章节创建成百上千个 `lv_obj_t` 行及子文本对象，同时频繁进行样式配置与同步文本构建，既造成 PSRAM / LVGL 对象堆瞬间暴涨与 OOM 空指针，也存在弹窗关闭与异步数据共享冲突的风险。
- **解决方法**：
  - **引用计数目录缓冲区**：在 [app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L174-L284) 引入 `toc_buf_t`（`toc_buf_wrap` / `toc_buf_retain` / `toc_buf_release`）与 `toc_modal_ctx_t`，绑定 `LV_EVENT_DELETE` 回调 `toc_modal_delete_cb()`，防止详情页/阅读页销毁或弹窗关闭时目录数据悬空。
  - **目录改为窗口化虚拟列表**：改用 `ui_vlist_create()`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L420-L433)），无论全书几百还是上千章，视口内仅复用固定数量的行对象，彻底消除节点爆炸与 OOM。

---

## 3. 瀑布流快速下滑崩溃（Core 0 `spi_bus_lock_bg_exit`）

- **日志来源**：`logs/瀑布往下滑的时候崩溃.log`
- **现象**：切换为瀑布流阅读模式并高速滑动时，日志高频刷出约 `427 bands` 局部刷新后突然发生 `Guru Meditation Error: Core 0 panic'ed (Load access fault)`，`MTVAL: 0x00000008`。
- **根因分析**：
  - 使用 `addr2line` 与反汇编定位 `0x50005aa2` 位于 ESP-IDF `spi_bus_lock.c` 的 `bg_exit_core`（连续读取 `lock->acquiring_dev` 及其偏移 `0x8` 字段）。
  - 系统初始化阶段 `display_init()` 在 `app_main()`（Core 0）上执行，使 LCD QSPI 的 `spi_intr` 中断默认注册在 **Core 0**；而 LVGL 主任务 `lvgl_port_task` 固定运行在 **Core 1**。
  - 在高帧率瀑布流快速滚动时，Core 0 上的 `spi_intr` 调用 `lvgl_port_notify_flush_ready` 唤醒 Core 1 的 `lvgl_port_task`，后者立即调用 `esp_lcd_panel_draw_bitmap` 并通过 `acquire_core` / `acquire_end_core` 修改 `lock->acquiring_dev`；同一时刻 Core 0 上的 `spi_intr` 尚未退出 `bg_exit_core`，读到已被置 `NULL` 的 `acquiring_dev`，解引用 `+0x8` 引发 `MTVAL: 0x00000008` 崩溃。
- **解决方法**：
  - 在 [display.c](file:///home/sakura/sakura-pod/main/core/hardware/display.c#L148) 的 SPI 总线配置中显式指定：
    ```c
    buscfg.isr_cpu_id = ESP_INTR_CPU_AFFINITY_1;
    ```
    将 LCD SPI 中断固定到与 `lvgl_port_task` 相同的 Core 1 上，从硬件调度层面消除跨核并发访问 `spi_bus_lock` 状态机的竞态。
- **验证结果**：100 帧瀑布流快速滑动压测连续刷新 `928 bands` 无任何崩溃或异常。

---

## 4. 抽屉与子页面交叉返回偶发崩溃（`Load address misaligned`）

- **日志来源**：`logs/偶发崩溃.log`
- **现象**：连续打开/返回小说页与系统抽屉后，在应用列表左边缘右滑返回时发生 `Core 1 panic'ed (Load address misaligned)`，`MTVAL: 0x0000008d`（日志见 `ui_gesture: edge close drawer`）。
- **根因分析**：
  - 通过 `addr2line` 解码现场 `MEPC: 0x500a30e8` / `RA: 0x500a5ba8`，定位到 [ui_gesture.c](file:///home/sakura/sakura-pod/main/core/ui/ui_gesture.c#L1024) 中 `ui_gesture_drawer_hide()` 调用 `lv_screen_load(ret)` 时传入了失效指针。
  - 此前提到的两个抽屉（控制中心与应用列表）共用**同一个全局指针** `s_drawer_host_screen`：
    1. 从首页打开应用列表时，`s_drawer_host_screen = main_screen`。
    2. 从应用列表启动小说页后，`ui_page` 将应用列表记为 `s_base_screen`。
    3. 在小说页内下拉打开过控制中心，`s_drawer_host_screen` 被覆盖为小说页 `novel_screen`。
    4. 随后退出小说页时，`ui_page_close()` 通过 `lv_obj_delete_async()` 销毁了 `novel_screen` 并切回 `app_list->screen`。
    5. 此时再左边缘右滑关闭应用列表抽屉，`ui_gesture_drawer_hide()` 仍从全局 `s_drawer_host_screen` 取出已被释放的 `novel_screen`，触发内存访问异常。
- **解决方法**（[ui_gesture.c](file:///home/sakura/sakura-pod/main/core/ui/ui_gesture.c#L52-L62)、[ui_gesture.c](file:///home/sakura/sakura-pod/main/core/ui/ui_gesture.c#L293-L329)）：
  - **宿主页与抽屉解耦隔离**：去掉全局 `s_drawer_host_screen`，将其移入 `struct ui_drawer`（每个抽屉独立持有 `d->host_screen`），关闭完成时清零。
  - **销毁监听与合法性校验**：通过 `drawer_set_host()` 为非主屏宿主绑定 `host_screen_delete_cb`（`LV_EVENT_DELETE`），宿主页销毁时自动把引用重置回 `s_main_screen` 并保护挂在宿主上的抽屉面板不被连带删除；切屏前统一由 `drawer_ret_screen()` 调用 `lv_obj_is_valid()` 校验指针合法性。
- **验证结果**：真机按相同链路（应用列表 → 小说 → 控制中心 → 关控制中心 → 关小说 → 左边缘关应用列表）压测，`Drawer + page delete crash repro PASSED without panic!`。

---

## 5. 分片搜索过程结果反复消失与再现（PSRAM 峰值 OOM）

- **现象**：搜索结果较多（例如搜索“萝莉”）时，30 个分片搜索执行过程中，列表内已显示的结果会突然全部清空，随后又出现，过一会又消失，日志中可见 `PSRAM` 剩余量下探至 `1083064`。
- **根因分析**：
  - 单个 `legado_book_t` 结构体内置 `LEGADO_MAX_SOURCES_PER_BOOK`（16 个书源详情），体积高达约 **13 KB/本**。搜索页同时驻留拼音输入法词库（约 1.07 MB）与底层书架封面缓存后，可用 PSRAM 约 1.6~2.6 MB。
  - 旧实现中，`legado_client_search_sharded()` 的 `merge_hit()` 使用 `2x` 扩容（峰值翻倍申请），且 `search_shard_cb()` 在**每个分片**完成时都将全量 `legado_book_t` 数组再次完整拷贝一份 `m->snapshot`（1 MB+），导致“检索工作数组 + 飞行快照 + UI 现存列表”三份大内存块并存。
  - 一旦 `psram_calloc` 失败返回 `NULL`，旧代码将 `m->count` 置 `0` 并直接覆盖 `ctx->books`，导致界面瞬间变空；旧 `ctx->books` 释放后 PSRAM 短暂恢复，下一分片申请成功，结果又重新出现，周而复始。
- **解决方法**：
  - **轻量 UI 展示快照（约 35 倍内存降幅）**：在 [app_novel.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L466-L491) 定义 `search_ui_item_t`（仅包含书名、作者、单行化简介和书源计数，约 354 B/本，96 本仅约 34 KB）。[build_ui_items()](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L621-L633) 与 [search_shard_cb()](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L701-L762) 仅同步该轻量数组，且在数量/书源数未变化且已有 UI 更新排队时跳过冗余拷贝。
  - **保护已有列表与零拷贝交接**：[search_ui_update_async()](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L635-L685) 仅在 `m->has_items` 为真时刷新列表数据（分片无新书时只更新状态文本），绝不因申请失败清空已有列表；搜索全部结束时零拷贝接管完整 `books` 指针。
  - **控制聚集数组上限与搜索中点击支持**：在 [legado_client.c](file:///home/sakura/sakura-pod/main/core/net/legado_client.c#L36) 设 `LEGADO_MAX_SEARCH_BOOKS = 96` 并改用 `+24` 线性扩容（[legado_client.c](file:///home/sakura/sakura-pod/main/core/net/legado_client.c#L413-L426)）；新增线程安全的 [legado_client_search_get_live_book()](file:///home/sakura/sakura-pod/main/core/net/legado_client.c#L554-L579)（声明于 [legado_client.h](file:///home/sakura/sakura-pod/main/core/net/legado_client.h#L84-L86)），保障分片尚未完成时点击列表行也能安全取出单本完整详情进入详情页。
- **验证结果**：真机带书架封面后台驻留完整搜索“萝莉”，列表数目从 `0 -> 26 -> 44 ...` 单调增长无任何回落（`dipped=0`），全程剩余 PSRAM > 1.37 MB。

---

## 6. 目录章节标题全部缺失（仅显示“第 X 章”）

- **现象**：多本书打开目录后仅显示“第 1 章 已缓存”、“第 2 章 已缓存”，完全看不到章节真实标题。
- **根因分析**：
  1. `legado-js-web` `/api/toc` 接口返回 JSON 的章节标题字段为 `"name"` 而非 `"title"`。
  2. 此前已有书籍在修复字段解析前将 `toc.json` 缓存写入 SD 卡，文件中所有章节 `"t"` 均为空字符串；离线优先读取命中旧 `toc.json` 后，`toc_bind_row()` 只能回退展示“第 X 章”。
- **解决方法**：
  - 在 [legado_client.c](file:///home/sakura/sakura-pod/main/core/net/legado_client.c#L646-L650) 的 `legado_client_fetch_toc()` 中兼容解析 `"title"` / `"name"` / `"chapterName"`。
  - 在 [novel_cache.c](file:///home/sakura/sakura-pod/main/core/storage/novel_cache.c#L495-L544) 的 `novel_cache_load_toc()` 中解析缓存时同时兼容 `"t"` / `"title"` / `"name"`，若发现旧缓存存在目录条目但全部标题均为空且当前 WiFi 已连接，则自动从网络重拉目录并覆盖重写 SD 卡上的 `toc.json`（离线时仍保留旧缓存可正常阅读）。
- **验证结果**：真机实测 SD 卡 3 本书均自动完成标题刷新，例如《变身滑稽萝莉》显示 `'第一章 抱着滑稽的小萝莉'`、`《凡人修仙之仙界篇》` 显示 `'仙界篇外传一'` / `'第一章 狐女'`。

---

## 7. 目录滑动卡顿及列表 UI 统一（对齐音乐 App 虚拟列表）

- **现象**：
  - 目录页往下滚动帧率极低、卡顿严重。
  - 目录列表、换源列表、搜索结果列表的行距/字体/布局未与系统音乐 App 播放列表统一。
- **根因分析**：
  1. **滚动期间阻塞 SD 卡 I/O**：原目录行绑定函数在 `LV_EVENT_SCROLL` 中对每一行实时调用 `novel_cache_is_chapter_cached()`（每次执行 `stat()` 系统调用访问 FatFs/SDMMC），并与后台预缓存任务竞争 SD 总线锁，直接阻塞 LVGL 渲染主线程。
  2. **非高亮行无效重刷**：`ui_vlist_row_set_highlight()` 每次重绑均无条件设置背景色与文字色，触发冗余布局/重绘无效化。
  3. **搜索流式更新强行重置滚动位置**：分片结果每到达一次便调用 `ui_vlist_set_count()`，内部调用 `lv_obj_scroll_to_y(..., 0)` 导致正在浏览的列表反复跳回顶部；且简介中包含 `\r\n` / 全角空格导致副标题行被挤偏。
- **解决方法**：
  - **目录零 I/O 位图预扫**：在 [novel_cache.c](file:///home/sakura/sakura-pod/main/core/storage/novel_cache.c#L588-L611)（声明于 [novel_cache.h](file:///home/sakura/sakura-pod/main/core/storage/novel_cache.h#L72-L74)）实现 `novel_cache_scan_cached_chapters()`，打开目录时由后台高优先本地任务 `toc_scan_task` 一次性 `opendir`/`readdir` 扫描 `chapters/` 目录构建内存位图；滚动过程 `toc_bind_row()` 仅查位图零阻塞（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L309-L372)）。
  - **虚拟列表高亮去重与保位增量更新**：
    - 在 [ui_vlist.c](file:///home/sakura/sakura-pod/main/core/ui/ui_vlist.c#L395-L422) 的 `ui_vlist_row_set_highlight()` 增加颜色一致提前返回。
    - 在 [ui_vlist.h](file:///home/sakura/sakura-pod/main/core/ui/ui_vlist.h#L30) 与 [ui_vlist.c](file:///home/sakura/sakura-pod/main/core/ui/ui_vlist.c#L328-L355) 新增 `ui_vlist_update_count()`，刷新数据时保留当前 `scroll_y` 位置（仅在列表缩小时夹紧上限）。
  - **目录 / 换源 / 搜索结果全面统一音乐 App 列表设计**：
    - 统一使用 `UI_COLOR_BG` 纯黑背景、`UI_PAGE_PAD_X`（16px）边距、`UI_LIST_PITCH`（112px 步距：`UI_MENU_ROW_H=100` + `UI_ROW_GAP=12`）、`ui_font_content()`（24px 标题 + 20px 副标题），及 `ui_vlist_row_set_highlight()` 当前项高亮。
    - 涉及 `open_source_picker()`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L131-L172)）、`open_toc_modal()`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L385-L441)）以及搜索页 `search_build()` + `sanitize_single_line()`（[app_novel.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L523-L572)、[app_novel.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L793-L841)）。
- **验证结果**：798 章目录连续 40 帧滚动耗时 `1004 ms`（`39.8 fps`）；搜索分片流式刷新时列表位置稳定保持，无回弹或卡顿。

---

## 8. 阅读交互体验与进度问题修复

- **左半屏上一章翻页位置错误**：
  - **问题**：在一章第一页点击左半屏向前翻页时，跳到了上一章第一页而非上一章末尾最后一页。
  - **解决**：新增 `reader_scroll_apply()` 与 `reader_goto_chapter_pos(ctx, cur_chapter - 1, -1)`（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L976-L991)、[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L1310-L1405)）；当传入 `target_scroll_y < 0` 时，先更新正文与布局，再读取 `lv_obj_get_scroll_bottom()` 滚动至上一章末尾。
- **仅向后预加载、向前翻页慢**：
  - **问题**：之前只预缓存当前章后面的章节，向左前翻上一章需要重新等待读取或请求网络。
  - **解决**：
    1. 后台预缓存 `prefetch_task_fn()` 改为以 `center_idx` 为中心按 `N+1, N-1, N+2, N-2, ...` 双向螺旋预缓存到 SD 卡（[novel_cache.c](file:///home/sakura/sakura-pod/main/core/storage/novel_cache.c#L678-L708)）。
    2. 阅读任务 `reader_load_task()` 同时从 SD 缓存读取 `prev_idx` 与 `next_idx` 两章正文写入 `ctx->prev_pre_text` / `ctx->next_pre_text` 内存槽，并在点击切章 `reader_goto_chapter_pos()` 时顺手保留刚离开的相邻章正文，实现前后双向翻页内存零等待切换（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L1118-L1348)）。
- **阅读进度保存/恢复丢失**：
  - **问题**：退出阅读页或返回详情页后再重进时，当前章节或页内 `scroll_y` 进度未同步更新或加载完成后被重置。
  - **解决**：
    - `reader_load_task()` 切章时将 `idx` 与 `target_scroll_y` 落盘；退出时 `reader_on_exit()` 读取当前实际 `scroll_y` 并调用 `novel_cache_update_progress()` 持久化（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L1665-L1680)）。
    - `detail_screen_loaded_cb()` 返回详情页时重新从书架条目同步最新 `cur_chapter`、`total_chapters` 与 `scroll_y`，同时 `shelf_screen_loaded_cb()` 按 `novel_cache_shelf_consume_dirty()` 刷新书架（[app_novel_reader.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel_reader.c#L718-L738)、[app_novel.c](file:///home/sakura/sakura-pod/main/core/ui/apps/app_novel.c#L415-L427)）。

---

## 9. 真机测试与最终固件构建记录

所有修复均在临时真机测试钩子验证通过后清理还原，并重新执行全量字体提取、编译、烧录及 12 秒开机串口监测：

- **构建命令**：`bash tools/gen_ui_fonts.sh && idf.py -p /dev/ttyACM0 build flash`
- **固件体积**：`sakura-pod.bin` 为 `0x37b7b0` 字节（小于 4 MB `0x400000` app 分区，剩余 `13%`），零编译错误与警告。
- **开机 12s 运行状态**（WiFi 已连接）：
  - 无 `Guru Meditation` / `assert` / `task_wdt` / `Out of memory` 日志。
  - `idle_10s` 内存快照：内部剩余 RAM `159883 B`（> 80 KB 要求），最大连续 DMA 块 `79872 B`（> 16 KB 要求），剩余 PSRAM `4653428 B`。
