#pragma once
#include <atomic>
#include <network.hpp>


namespace rack {
namespace network {


/** Called on the download thread with progress in [0, 1]. */
typedef void (*DownloadProgressCallback)(float progress, void* userData);


/** Like requestDownloadAtomic(), also reports progress to `callback`.
Used by library to keep its legacy ABI `updateProgress` mirror synchronized.
*/
bool requestDownloadAtomicWithProgressCallback(const std::string& url, const std::string& filename,
                                               std::atomic<float>* progress,
                                               DownloadProgressCallback callback, void* callbackData,
                                               const CookieMap& cookies = {});


} // namespace network
} // namespace rack
