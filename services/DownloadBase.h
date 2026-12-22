#pragma once

#include <string>

namespace UEAdminAPI
{
namespace Services
{

inline bool IsConfigBlank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// 安装包下载基址（纯函数，便于单测）：
//   cdn 为空  -> {serverHost}/api/update/download/    源站直连，与历史行为完全一致
//   cdn 非空  -> {cdn}/api/update/public/download/    CDN 回源公共下载接口
// cdn 允许只写域名，也允许直接写全前缀；首尾空白与尾部斜杠会被规整掉。
inline std::string BuildDownloadBase(const std::string &serverHost, const std::string &cdn)
{
    std::size_t begin = 0;
    while (begin < cdn.size() && IsConfigBlank(cdn[begin]))
        ++begin;

    std::size_t end = cdn.size();
    while (end > begin && (IsConfigBlank(cdn[end - 1]) || cdn[end - 1] == '/'))
        --end;

    const std::string base = cdn.substr(begin, end - begin);
    if (base.empty())
        return serverHost + "/api/update/download/";

    const std::string path = "/api/update/public/download";
    if (base.size() >= path.size() &&
        base.compare(base.size() - path.size(), path.size(), path) == 0)
        return base + "/";
    return base + path + "/";
}

} // namespace Services
} // namespace UEAdminAPI
