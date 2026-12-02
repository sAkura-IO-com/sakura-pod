#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* 封面压力测试：SD 挂载且曲库就绪后，循环解码并渲染全部歌曲封面。
 * 仅在 CONFIG_POD_COVER_STRESS 下编译。 */
void cover_stress_start(void);

#ifdef __cplusplus
}
#endif
