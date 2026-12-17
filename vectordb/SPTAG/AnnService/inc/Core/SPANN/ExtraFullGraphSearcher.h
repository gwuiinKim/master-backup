// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT License.

#ifndef _SPTAG_SPANN_EXTRASEARCHER_H_
#define _SPTAG_SPANN_EXTRASEARCHER_H_

#include "inc/Helper/VectorSetReader.h"
#include "inc/Helper/AsyncFileReader.h"
#include "IExtraSearcher.h"
#include "inc/Core/Common/TruthSet.h"
#include "Compressor.h"

#include <map>
#include <cmath>
#include <climits>
#include <future>
#include <numeric>
#include <fstream>
#include <mutex>
#include <cstdlib>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <sstream>
#include <iomanip>
#include <type_traits>

namespace SPTAG
{
    namespace SPANN
    {
        extern std::function<std::shared_ptr<Helper::DiskIO>(void)> f_createAsyncIO;

        struct Selection {
            std::string m_tmpfile;
            size_t m_totalsize;
            size_t m_start;
            size_t m_end;
            std::vector<Edge> m_selections;
            static EdgeCompare g_edgeComparer;

            Selection(size_t totalsize, std::string tmpdir) : m_tmpfile(tmpdir + FolderSep + "selection_tmp"), m_totalsize(totalsize), m_start(0), m_end(totalsize) { remove(m_tmpfile.c_str()); m_selections.resize(totalsize); }

            ErrorCode SaveBatch()
            {
                auto f_out = f_createIO();
                if (f_out == nullptr || !f_out->Initialize(m_tmpfile.c_str(), std::ios::out | std::ios::binary | (fileexists(m_tmpfile.c_str()) ? std::ios::in : 0))) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot open %s to save selection for batching!\n", m_tmpfile.c_str());
                    return ErrorCode::FailedOpenFile;
                }
                if (f_out->WriteBinary(sizeof(Edge) * (m_end - m_start), (const char*)m_selections.data(), sizeof(Edge) * m_start) != sizeof(Edge) * (m_end - m_start)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot write to %s!\n", m_tmpfile.c_str());
                    return ErrorCode::DiskIOFail;
                }
                std::vector<Edge> batch_selection;
                m_selections.swap(batch_selection);
                m_start = m_end = 0;
                return ErrorCode::Success;
            }

            ErrorCode LoadBatch(size_t start, size_t end)
            {
                auto f_in = f_createIO();
                if (f_in == nullptr || !f_in->Initialize(m_tmpfile.c_str(), std::ios::in | std::ios::binary)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot open %s to load selection batch!\n", m_tmpfile.c_str());
                    return ErrorCode::FailedOpenFile;
                }

                size_t readsize = end - start;
                m_selections.resize(readsize);
                if (f_in->ReadBinary(readsize * sizeof(Edge), (char*)m_selections.data(), start * sizeof(Edge)) != readsize * sizeof(Edge)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot read from %s! start:%zu size:%zu\n", m_tmpfile.c_str(), start, readsize);
                    return ErrorCode::DiskIOFail;
                }
                m_start = start;
                m_end = end;
                return ErrorCode::Success;
            }

            size_t lower_bound(SizeType node)
            {
                auto ptr = std::lower_bound(m_selections.begin(), m_selections.end(), node, g_edgeComparer);
                return m_start + (ptr - m_selections.begin());
            }

            Edge& operator[](size_t offset)
            {
                if (offset < m_start || offset >= m_end) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Error read offset in selections:%zu\n", offset);
                }
                return m_selections[offset - m_start];
            }
        };

        inline void TracePostingVectorDistance(int queryId, int postingId, int vectorId, float distance)
        {
            const char* tracePath = std::getenv("SPTAG_VECTOR_TRACE");
            if (tracePath == nullptr || tracePath[0] == '\0') return;

            static std::mutex s_traceMutex;
            static bool s_headerWritten = false;

            std::lock_guard<std::mutex> lock(s_traceMutex);
            std::ofstream ofs(tracePath, std::ios::out | std::ios::app);
            if (!ofs) return;

            if (!s_headerWritten)
            {
                ofs << "# query_id\tposting_id\tvector_id\tdistance\n";
                s_headerWritten = true;
            }

            ofs << queryId << '\t' << postingId << '\t' << vectorId << '\t' << distance << '\n';
        }

        inline std::string BuildFlipHistogramSummary(const std::vector<std::uint64_t>& hist)
        {
            std::ostringstream oss;
            bool first = true;
            for (size_t i = 0; i < hist.size(); ++i)
            {
                if (hist[i] == 0) continue;
                if (!first) oss << ',';
                oss << i << ':' << hist[i];
                first = false;
            }
            return first ? std::string("none") : oss.str();
        }

        inline std::string BuildOverallLine(std::uint64_t queries, std::uint64_t checked, std::uint64_t pruned)
        {
            const double ratio = (checked == 0) ? 0.0 : (100.0 * static_cast<double>(pruned) / static_cast<double>(checked));
            std::ostringstream oss;
            oss << "# overall_queries=" << queries
                << '\t' << "overall_total_vectors=" << checked
                << '\t' << "overall_pruned_vectors=" << pruned
                << '\t' << "overall_prune_ratio_pct=" << std::fixed << std::setprecision(6) << ratio;
            std::string line = oss.str();
            const size_t kLineWidth = 256;
            if (line.size() + 1 < kLineWidth) line.append(kLineWidth - line.size() - 1, ' ');
            line.push_back('\n');
            return line;
        }

        struct TraceAggregate
        {
            std::uint64_t queries = 0;
            std::uint64_t checked = 0;
            std::uint64_t pruned = 0;
            std::uint64_t pendingQueries = 0;
            bool initialized = false;
            bool hasPendingOverall = false;
            std::ostringstream pendingRows;
        };

        static std::mutex s_traceMutex;
        static std::unordered_map<std::string, TraceAggregate> s_aggregates;
        static constexpr std::uint64_t kTraceFlushInterval = 1000;

        inline void FlushTraceAggregateUnlocked(const std::string& tracePath, TraceAggregate& agg)
        {
            if (!agg.initialized) return;
            if (!agg.hasPendingOverall && agg.pendingQueries == 0) return;

            std::fstream io(tracePath, std::ios::in | std::ios::out | std::ios::binary);
            if (!io) return;
            const std::string overall = BuildOverallLine(agg.queries, agg.checked, agg.pruned);
            io.seekp(0);
            io.write(overall.data(), static_cast<std::streamsize>(overall.size()));
            io.flush();
            io.close();

            if (agg.pendingQueries > 0)
            {
                std::ofstream ofs(tracePath, std::ios::out | std::ios::app);
                if (!ofs) return;
                ofs << agg.pendingRows.str();
                ofs.flush();
                agg.pendingRows.str(std::string());
                agg.pendingRows.clear();
                agg.pendingQueries = 0;
            }

            agg.hasPendingOverall = false;
        }

        inline void FlushAllTraceAggregatesOnExit()
        {
            std::lock_guard<std::mutex> lock(s_traceMutex);
            for (auto& kv : s_aggregates)
            {
                FlushTraceAggregateUnlocked(kv.first, kv.second);
            }
        }

        inline void TraceVectorPruneSummary(const std::string& tracePath, int queryId, std::uint64_t checked, std::uint64_t pruned, const std::vector<std::uint64_t>& flipHist)
        {
            if (tracePath.empty()) return;

            static bool s_exitFlushRegistered = []() {
                std::atexit(FlushAllTraceAggregatesOnExit);
                return true;
            }();
            (void)s_exitFlushRegistered;

            std::lock_guard<std::mutex> lock(s_traceMutex);
            TraceAggregate& agg = s_aggregates[tracePath];
            if (!agg.initialized)
            {
                std::ofstream initOfs(tracePath, std::ios::out | std::ios::trunc);
                if (!initOfs) return;
                initOfs << BuildOverallLine(0, 0, 0);
                initOfs << "# query_id	query_total_vectors	query_pruned_vectors	query_prune_ratio_pct	flip_count_histogram\n";
                agg.initialized = true;
            }

            agg.queries += 1;
            agg.checked += checked;
            agg.pruned += pruned;
            agg.hasPendingOverall = true;

            const double queryRatio = (checked == 0) ? 0.0 : (100.0 * static_cast<double>(pruned) / static_cast<double>(checked));
            agg.pendingRows << queryId << '\t' << checked << '\t' << pruned << '\t' << queryRatio << '\t' << BuildFlipHistogramSummary(flipHist) << '\n';
            agg.pendingQueries += 1;

            if (agg.pendingQueries >= kTraceFlushInterval)
            {
                FlushTraceAggregateUnlocked(tracePath, agg);
            }
        }


#define DecompressPosting(){\
        p_postingListFullData = (char*)p_exWorkSpace->m_decompressBuffer.GetBuffer(); \
        if (listInfo->listEleCount < 0) { \
            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d has negative listEleCount %d.\n", listInfo - m_listInfos.data(), listInfo->listEleCount);\
            return;\
        }\
        if (listInfo->listEleCount != 0) { \
            std::size_t totalBytesLocal = (static_cast<size_t>(listInfo->listPageCount) << PageSizeEx); \
            std::size_t expectedDecompSize = static_cast<std::size_t>(listInfo->listEleCount) * m_vectorInfoSize; \
            if (listInfo->pageOffset > totalBytesLocal || listInfo->listTotalBytes > (totalBytesLocal - listInfo->pageOffset)) { \
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d has invalid compressed range. pageOffset=%u listTotalBytes=%zu totalBytes=%zu.\n", listInfo - m_listInfos.data(), listInfo->pageOffset, listInfo->listTotalBytes, totalBytesLocal);\
                return;\
            }\
            if (expectedDecompSize > p_exWorkSpace->m_decompressBuffer.GetPageSize()) { \
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d decompressed buffer overflow risk. required=%zu buffer=%zu.\n", listInfo - m_listInfos.data(), expectedDecompSize, p_exWorkSpace->m_decompressBuffer.GetPageSize());\
                return;\
            }\
            std::size_t sizePostingListFullData;\
            try {\
                sizePostingListFullData = m_pCompressor->Decompress(buffer + listInfo->pageOffset, listInfo->listTotalBytes, p_postingListFullData, expectedDecompSize, m_enableDictTraining);\
            }\
            catch (std::runtime_error& err) {\
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Decompress postingList %d  failed! %s, \n", listInfo - m_listInfos.data(), err.what());\
                return;\
            }\
            if (sizePostingListFullData != expectedDecompSize) {\
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d decompressed size not match! %zu, %zu, \n", listInfo - m_listInfos.data(), sizePostingListFullData, expectedDecompSize);\
                return;\
            }\
        }\
}\

#define DecompressPostingIterative(){\
        p_postingListFullData = (char*)p_exWorkSpace->m_decompressBuffer.GetBuffer(); \
        if (listInfo->listEleCount < 0) { \
            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d has negative listEleCount %d.\n", listInfo - m_listInfos.data(), listInfo->listEleCount);\
        } else if (listInfo->listEleCount != 0) { \
            std::size_t totalBytesLocal = (static_cast<size_t>(listInfo->listPageCount) << PageSizeEx); \
            std::size_t expectedDecompSize = static_cast<std::size_t>(listInfo->listEleCount) * m_vectorInfoSize; \
            if (listInfo->pageOffset > totalBytesLocal || listInfo->listTotalBytes > (totalBytesLocal - listInfo->pageOffset)) { \
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d has invalid compressed range. pageOffset=%u listTotalBytes=%zu totalBytes=%zu.\n", listInfo - m_listInfos.data(), listInfo->pageOffset, listInfo->listTotalBytes, totalBytesLocal);\
            } else if (expectedDecompSize > p_exWorkSpace->m_decompressBuffer.GetPageSize()) { \
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d decompressed buffer overflow risk. required=%zu buffer=%zu.\n", listInfo - m_listInfos.data(), expectedDecompSize, p_exWorkSpace->m_decompressBuffer.GetPageSize());\
            } else { \
            std::size_t sizePostingListFullData;\
            try {\
                sizePostingListFullData = m_pCompressor->Decompress(buffer + listInfo->pageOffset, listInfo->listTotalBytes, p_postingListFullData, expectedDecompSize, m_enableDictTraining);\
                if (sizePostingListFullData != expectedDecompSize) {\
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d decompressed size not match! %zu, %zu, \n", listInfo - m_listInfos.data(), sizePostingListFullData, expectedDecompSize);\
                }\
             }\
            catch (std::runtime_error& err) {\
                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Decompress postingList %d  failed! %s, \n", listInfo - m_listInfos.data(), err.what());\
            }\
            }\
        }\
}\

#define ProcessPosting() \
        for (int i = 0; i < listInfo->listEleCount; i++) { \
            uint64_t offsetVectorID, offsetVector;\
            (this->*m_parsePosting)(offsetVectorID, offsetVector, i, listInfo->listEleCount);\
            int vectorID = *(reinterpret_cast<int*>(p_postingListFullData + offsetVectorID));\
            if (p_exWorkSpace->m_deduper.CheckAndSet(vectorID)) continue; \
            (this->*m_parseEncoding)(p_index, listInfo, (ValueType*)(p_postingListFullData + offsetVector));\
            p_exWorkSpace->m_pruneChecked++; \
            bool pruned = this->ShouldPruneByBitFlipBound(p_exWorkSpace, queryResults, (ValueType*)(p_postingListFullData + offsetVector), \
                vectorID, queryResults.worstDist()); \
            if (pruned) { p_exWorkSpace->m_prunePruned++; continue; } \
            auto distance2leaf = this->ComputePostingDistance(queryResults, p_index, (ValueType*)(p_postingListFullData + offsetVector)); \
            TracePostingVectorDistance(p_exWorkSpace->m_queryID, static_cast<int>(listInfo - m_listInfos.data()), vectorID, distance2leaf); \
            queryResults.AddPoint(vectorID, distance2leaf); \
        } \

#define ProcessPostingOffset() \
        while (p_exWorkSpace->m_offset < listInfo->listEleCount) { \
            uint64_t offsetVectorID, offsetVector;\
            (this->*m_parsePosting)(offsetVectorID, offsetVector, p_exWorkSpace->m_offset, listInfo->listEleCount);\
            p_exWorkSpace->m_offset++;\
            int vectorID = *(reinterpret_cast<int*>(p_postingListFullData + offsetVectorID));\
            if (p_exWorkSpace->m_deduper.CheckAndSet(vectorID)) continue; \
            (this->*m_parseEncoding)(p_index, listInfo, (ValueType*)(p_postingListFullData + offsetVector));\
            p_exWorkSpace->m_pruneChecked++; \
            bool pruned = this->ShouldPruneByBitFlipBound(p_exWorkSpace, queryResults, (ValueType*)(p_postingListFullData + offsetVector), \
                vectorID, queryResults.worstDist()); \
            if (pruned) { p_exWorkSpace->m_prunePruned++; continue; } \
            auto distance2leaf = this->ComputePostingDistance(queryResults, p_index, (ValueType*)(p_postingListFullData + offsetVector)); \
            TracePostingVectorDistance(p_exWorkSpace->m_queryID, static_cast<int>(listInfo - m_listInfos.data()), vectorID, distance2leaf); \
            queryResults.AddPoint(vectorID, distance2leaf); \
            foundResult = true;\
            break;\
        } \
        if (p_exWorkSpace->m_offset == listInfo->listEleCount) { \
            p_exWorkSpace->m_pi++; \
            p_exWorkSpace->m_offset = 0; \
        } \

        template <typename ValueType>
        class ExtraFullGraphSearcher : public IExtraSearcher
        {
        public:
            ExtraFullGraphSearcher()
            {
                m_enableDeltaEncoding = false;
                m_enablePostingListRearrange = false;
                m_enableDataCompression = false;
                m_enableDictTraining = true;
                m_rerankingNum = 0;
                m_selectivity = 5.0;
            }

            virtual ~ExtraFullGraphSearcher()
            {
            }

            virtual bool LoadIndex(Options& p_opt) {
                m_extraFullGraphFile = p_opt.m_indexDirectory + FolderSep + p_opt.m_ssdIndex;
                std::string curFile = m_extraFullGraphFile;
                p_opt.m_searchPostingPageLimit = max(p_opt.m_searchPostingPageLimit, static_cast<int>((p_opt.m_postingVectorLimit * (p_opt.m_dim * sizeof(ValueType) + sizeof(int)) + PageSize - 1) / PageSize));
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Load index with posting page limit:%d\n", p_opt.m_searchPostingPageLimit);
                do {
                    auto curIndexFile = f_createAsyncIO();
                    if (curIndexFile == nullptr || !curIndexFile->Initialize(curFile.c_str(), std::ios::binary | std::ios::in, 
#ifndef _MSC_VER
#ifdef BATCH_READ
                        p_opt.m_searchInternalResultNum, 2, 2, p_opt.m_iSSDNumberOfThreads
#else
                        p_opt.m_searchInternalResultNum * p_opt.m_iSSDNumberOfThreads / p_opt.m_ioThreads + 1, 2, 2, p_opt.m_ioThreads
#endif
/*
#ifdef BATCH_READ
                        max(p_opt.m_searchInternalResultNum*m_vectorInfoSize, 1 << 12), 2, 2, p_opt.m_iSSDNumberOfThreads
#else
                        p_opt.m_searchInternalResultNum* p_opt.m_iSSDNumberOfThreads / p_opt.m_ioThreads + 1, 2, 2, p_opt.m_ioThreads
#endif
*/
#else
                        (p_opt.m_searchPostingPageLimit + 1) * PageSize, 2, 2, (std::uint16_t)p_opt.m_ioThreads
#endif
                    )) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot open file:%s!\n", curFile.c_str());
                        return false;
                    }

                    m_indexFiles.emplace_back(curIndexFile);
                    try {
                        m_totalListCount += LoadingHeadInfo(curFile, p_opt.m_searchPostingPageLimit, m_listInfos);
                    } 
                    catch (std::exception& e)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Error occurs when loading HeadInfo:%s\n", e.what());
                        return false;
                    }

                    curFile = m_extraFullGraphFile + "_" + std::to_string(m_indexFiles.size());
                } while (fileexists(curFile.c_str()));
                m_oneContext = (m_indexFiles.size() == 1);

                m_enableDeltaEncoding = p_opt.m_enableDeltaEncoding;
                m_enablePostingListRearrange = p_opt.m_enablePostingListRearrange;
                m_enableDataCompression = p_opt.m_enableDataCompression;
                m_enableDictTraining = p_opt.m_enableDictTraining;
                m_isBQ = p_opt.m_isbq;
                m_bqThresholdFile = p_opt.m_bqThresholdFile;
                m_distCalcMethod = p_opt.m_distCalcMethod;
                m_enableVectorBitFlipPrune = p_opt.m_enableVectorBitFlipPrune;
                m_enableRandomBitFlipInjection = p_opt.m_enableRandomBitFlipInjection;
                m_enableDirectionConstraint = p_opt.m_enableDirectionConstraint;
                m_enableDynamicFlipScale = p_opt.m_enableDynamicFlipScale;
                m_isOnlyMantissa = (p_opt.m_isOnlyMantissa && std::is_same<ValueType, float>::value);
                m_exponent = p_opt.m_exponent;
                m_mantissaBits = std::max(1, std::min(31, p_opt.m_mantissaBits));
                m_bitFlipPer8192 = p_opt.m_bitFlipPer8192;
                m_bitFlipSeed = static_cast<std::uint64_t>(p_opt.m_bitFlipSeed);
                m_enableVectorPruneTrace = p_opt.m_enableVectorPruneTrace;
                m_vectorPruneTracePath = p_opt.m_vectorPruneTracePath;
                m_enableFANNSBreakdown = p_opt.m_enableFANNSBreakdown;
                m_useFANNSISP = p_opt.m_useFANNSISP;
                if (p_opt.m_isOnlyMantissa && !std::is_same<ValueType, float>::value)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Warning, "IsOnlyMantissa is true but ValueType is not Float. Ignored.\n");
                }
                if (m_isOnlyMantissa)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info,
                        "IsOnlyMantissa enabled: apply exponent scale 2^%d, mantissa bits=%d for distance/bit-flip prune.\n",
                        m_exponent, m_mantissaBits);
                }
                // Keep backward compatibility: if RerankingNum is unset, fall back to ResultNum.
                m_rerankingNum = (p_opt.m_rerankingNum > 0) ? p_opt.m_rerankingNum : p_opt.m_resultNum;
                m_selectivity = (std::isfinite(p_opt.m_selectivity) && p_opt.m_selectivity > 0.0f && p_opt.m_selectivity <= 100.0f)
                    ? p_opt.m_selectivity
                    : 5.0;

                if (m_isBQ && !LoadBQThresholds(p_opt.m_indexDirectory))
                {
                    return false;
                }

                if (m_enablePostingListRearrange) m_parsePosting = &ExtraFullGraphSearcher<ValueType>::ParsePostingListRearrange;
                else m_parsePosting = &ExtraFullGraphSearcher<ValueType>::ParsePostingList;
                if (m_enableDeltaEncoding) m_parseEncoding = &ExtraFullGraphSearcher<ValueType>::ParseDeltaEncoding;
                else m_parseEncoding = &ExtraFullGraphSearcher<ValueType>::ParseEncoding;
                
                m_listPerFile = static_cast<int>((m_totalListCount + m_indexFiles.size() - 1) / m_indexFiles.size());

#ifndef _MSC_VER
                Helper::AIOTimeout.tv_nsec = p_opt.m_iotimeout * 1000;
#endif
                return true;
            }

            virtual void SearchIndex(ExtraWorkSpace* p_exWorkSpace,
                QueryResult& p_queryResults,
                std::shared_ptr<VectorIndex> p_index,
                SearchStats* p_stats,
                std::set<int>* truth, std::map<int, std::set<int>>* found)
            {
                const uint32_t postingListCount = static_cast<uint32_t>(p_exWorkSpace->m_postingIDs.size());

                COMMON::QueryResultSet<ValueType>& queryResults = *((COMMON::QueryResultSet<ValueType>*)&p_queryResults);
                PrepareBitFlipPruneQueryState(p_exWorkSpace, queryResults);
                const bool collectBreakdown = m_enableFANNSBreakdown && p_stats != nullptr;
                std::chrono::steady_clock::time_point breakdownStart;
                std::chrono::steady_clock::time_point ioEnd;
                double hostIOWaitMs = 0.0;
                if (collectBreakdown) breakdownStart = std::chrono::steady_clock::now();
 
                // int dimension  = p_index->GetFeatureDim();
                // VectorValueType valueType =  p_index->GetVectorValueType();

                // printf("rerankingNum in extra search: %d\n", m_rerankingNum);

                int diskRead = 0;
                int diskIO = 0;
                int listElements = 0;

#if defined(ASYNC_READ) && !defined(BATCH_READ)
                int unprocessed = 0;
#endif

                for (uint32_t pi = 0; pi < postingListCount; ++pi)
                {
                    auto curPostingID = p_exWorkSpace->m_postingIDs[pi];
                    ListInfo* listInfo = &(m_listInfos[curPostingID]);
                    int fileid = m_oneContext? 0: curPostingID / m_listPerFile;

#ifndef BATCH_READ
                    Helper::DiskIO* indexFile = m_indexFiles[fileid].get();
#endif

                    diskRead += listInfo->listPageCount;
                    diskIO += 1;
                    listElements += listInfo->listEleCount;

                    size_t totalBytes = (static_cast<size_t>(listInfo->listPageCount) << PageSizeEx);
                    char* buffer = (char*)((p_exWorkSpace->m_pageBuffers[pi]).GetBuffer());
                    if (totalBytes > p_exWorkSpace->m_pageBuffers[pi].GetPageSize()) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d read buffer overflow risk. required=%zu buffer=%zu.\n",
                            curPostingID, totalBytes, p_exWorkSpace->m_pageBuffers[pi].GetPageSize());
                        continue;
                    }

#ifdef ASYNC_READ       
                    auto& request = p_exWorkSpace->m_diskRequests[pi];
                    request.m_offset = listInfo->listOffset;
                    request.m_readSize = totalBytes;
                    request.m_buffer = buffer;
                    request.m_status = (fileid << 16) | p_exWorkSpace->m_spaceID;
                    request.m_payload = (void*)listInfo; 
                    request.m_success = false;

#ifdef BATCH_READ // async batch read
                    request.m_callback = [&p_exWorkSpace, &queryResults, &p_index, &request, this](bool success)
                    {
                        char* buffer = request.m_buffer;
                        ListInfo* listInfo = (ListInfo*)(request.m_payload);

                        // decompress posting list
                        char* p_postingListFullData = buffer + listInfo->pageOffset;
                        if (m_enableDataCompression)
                        {
                            DecompressPosting();
                        }

                        ProcessPosting();
                    };
#else // async read
                    request.m_callback = [&p_exWorkSpace, &request](bool success)
                    {
                        p_exWorkSpace->m_processIocp.push(&request);
                    };

                    ++unprocessed;
                    if (!(indexFile->ReadFileAsync(request)))
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read file!\n");
                        unprocessed--;
                    }
#endif
#else // sync read
                    auto numRead = indexFile->ReadBinary(totalBytes, buffer, listInfo->listOffset);
                    if (numRead != totalBytes) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "File %s read bytes, expected: %zu, acutal: %llu.\n", m_extraFullGraphFile.c_str(), totalBytes, numRead);
                        throw std::runtime_error("File read mismatch");
                    }
                    // decompress posting list
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression)
                    {
                        DecompressPosting();
                    }

                    ProcessPosting();
#endif
                }

#ifdef ASYNC_READ
#ifdef BATCH_READ
                if (collectBreakdown)
                {
                    const auto ioStart = std::chrono::steady_clock::now();
                    p_stats->m_diskRequestPrepareLatency = std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(ioStart - breakdownStart).count();
                }
#if IFP_READ
                BatchReadFileAsync(m_indexFiles, (p_exWorkSpace->m_diskRequests).data(), postingListCount, p_index, m_rerankingNum, m_selectivity, collectBreakdown ? &hostIOWaitMs : nullptr, m_useFANNSISP);
#else
                BatchReadFileAsync(m_indexFiles, (p_exWorkSpace->m_diskRequests).data(), postingListCount);

#endif
                if (collectBreakdown)
                {
                    ioEnd = std::chrono::steady_clock::now();
                    p_stats->m_hostIOWaitLatency = hostIOWaitMs;
                }
                #else
                while (unprocessed > 0)
                {
                    Helper::AsyncReadRequest* request;
                    if (!(p_exWorkSpace->m_processIocp.pop(request))) break;

                    --unprocessed;
                    char* buffer = request->m_buffer;
                    ListInfo* listInfo = static_cast<ListInfo*>(request->m_payload);
                    // decompress posting list
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression)
                    {
                        DecompressPosting();
                    }

                    ProcessPosting();
                }
#endif
#endif
                if (truth) {
                    for (uint32_t pi = 0; pi < postingListCount; ++pi)
                    {
                        auto curPostingID = p_exWorkSpace->m_postingIDs[pi];

                        ListInfo* listInfo = &(m_listInfos[curPostingID]);
                        char* buffer = (char*)((p_exWorkSpace->m_pageBuffers[pi]).GetBuffer());

                        char* p_postingListFullData = buffer + listInfo->pageOffset;
                        if (m_enableDataCompression)
                        {
                            p_postingListFullData = (char*)p_exWorkSpace->m_decompressBuffer.GetBuffer();
                            if (listInfo->listEleCount != 0)
                            {
                                try {
                                    m_pCompressor->Decompress(buffer + listInfo->pageOffset, listInfo->listTotalBytes, p_postingListFullData, listInfo->listEleCount * m_vectorInfoSize, m_enableDictTraining);
                                }
                                catch (std::runtime_error& err) {
                                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Decompress postingList %d  failed! %s, \n", curPostingID, err.what());
                                    continue;
                                }
                            }
                        }

                        for (size_t i = 0; i < listInfo->listEleCount; ++i) {
                            uint64_t offsetVectorID = m_enablePostingListRearrange ? (m_vectorInfoSize - sizeof(int)) * listInfo->listEleCount + sizeof(int) * i : m_vectorInfoSize * i; \
                            int vectorID = *(reinterpret_cast<int*>(p_postingListFullData + offsetVectorID)); \
                            if (truth && truth->count(vectorID)) (*found)[curPostingID].insert(vectorID);
                        }
                    }
                }

                if (p_stats) 
                {
                    p_stats->m_totalListElementsCount = listElements;
                    p_stats->m_diskIOCount = diskIO;
                    p_stats->m_diskAccessCount = diskRead;
                    if (collectBreakdown)
                    {
                        const auto breakdownEnd = std::chrono::steady_clock::now();
                        p_stats->m_diskPostProcessLatency = std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(breakdownEnd - ioEnd).count();
                    }
                }
                if (m_enableVectorPruneTrace)
                {
                    TraceVectorPruneSummary(m_vectorPruneTracePath, p_exWorkSpace->m_queryID, p_exWorkSpace->m_pruneChecked, p_exWorkSpace->m_prunePruned, p_exWorkSpace->m_flipCountHistogram);
                }
            }

            // 어차피 이거는 실행이 안되네
            virtual void SearchIndexWithoutParsing(ExtraWorkSpace* p_exWorkSpace)
            {
                const uint32_t postingListCount = static_cast<uint32_t>(p_exWorkSpace->m_postingIDs.size());

                int diskRead = 0;
                int diskIO = 0;
                int listElements = 0;

#if defined(ASYNC_READ) && !defined(BATCH_READ)
                int unprocessed = 0;
#endif

                for (uint32_t pi = 0; pi < postingListCount; ++pi)
                {
                    auto curPostingID = p_exWorkSpace->m_postingIDs[pi];
                    ListInfo* listInfo = &(m_listInfos[curPostingID]);
                    int fileid = m_oneContext ? 0 : curPostingID / m_listPerFile;

#ifndef BATCH_READ
                    Helper::DiskIO* indexFile = m_indexFiles[fileid].get();
#endif

                    diskRead += listInfo->listPageCount;
                    diskIO += 1;
                    listElements += listInfo->listEleCount;

                    size_t totalBytes = (static_cast<size_t>(listInfo->listPageCount) << PageSizeEx);
                    char* buffer = (char*)((p_exWorkSpace->m_pageBuffers[pi]).GetBuffer());
                    if (totalBytes > p_exWorkSpace->m_pageBuffers[pi].GetPageSize()) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d read buffer overflow risk. required=%zu buffer=%zu.\n",
                            curPostingID, totalBytes, p_exWorkSpace->m_pageBuffers[pi].GetPageSize());
                        continue;
                    }

#ifdef ASYNC_READ       
                    auto& request = p_exWorkSpace->m_diskRequests[pi];
                    request.m_offset = listInfo->listOffset;
                    request.m_readSize = totalBytes;
                    request.m_buffer = buffer;
                    request.m_status = (fileid << 16) | p_exWorkSpace->m_spaceID;
                    request.m_payload = (void*)listInfo;
                    request.m_success = false;


#ifdef BATCH_READ // async batch read
                    request.m_callback = [this](bool success)
                    {
                        //char* buffer = request.m_buffer;
                        //ListInfo* listInfo = (ListInfo*)(request.m_payload);

                        // decompress posting list
                        /*
                        char* p_postingListFullData = buffer + listInfo->pageOffset;
                        if (m_enableDataCompression)
                        {
                            DecompressPosting();
                        }

                        ProcessPosting();
                        */
                    };
#else // async read
                    request.m_callback = [&p_exWorkSpace, &request](bool success)
                    {
                        p_exWorkSpace->m_processIocp.push(&request);
                    };

                    ++unprocessed;
                    if (!(indexFile->ReadFileAsync(request)))
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read file!\n");
                        unprocessed--;
                    }
#endif
#else // sync read
                    auto numRead = indexFile->ReadBinary(totalBytes, buffer, listInfo->listOffset);
                    if (numRead != totalBytes) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "File %s read bytes, expected: %zu, acutal: %llu.\n", m_extraFullGraphFile.c_str(), totalBytes, numRead);
                        throw std::runtime_error("File read mismatch");
                    }
                    // decompress posting list
                    /*
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression)
                    {
                        DecompressPosting();
                    }

                    ProcessPosting();
                    */
#endif
                }

#ifdef ASYNC_READ
#ifdef BATCH_READ
#if IFP_READ
                BatchReadFileAsync(m_indexFiles, (p_exWorkSpace->m_diskRequests).data(), postingListCount, nullptr, m_rerankingNum, m_selectivity, nullptr, m_useFANNSISP);
#else
                BatchReadFileAsync(m_indexFiles, (p_exWorkSpace->m_diskRequests).data(), postingListCount);
#endif
#else
                while (unprocessed > 0)
                {
                    Helper::AsyncReadRequest* request;
                    if (!(p_exWorkSpace->m_processIocp.pop(request))) break;

                    --unprocessed;
                    char* buffer = request->m_buffer;
                    ListInfo* listInfo = static_cast<ListInfo*>(request->m_payload);
                    // decompress posting list
                    /*
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression)
                    {
                        DecompressPosting();
                    }

                    ProcessPosting();
                    */
                }
#endif
#endif
            }

            virtual bool SearchNextInPosting(ExtraWorkSpace* p_exWorkSpace,
                QueryResult& p_queryResults,
		std::shared_ptr<VectorIndex>& p_index)
            {
                COMMON::QueryResultSet<ValueType>& queryResults = *((COMMON::QueryResultSet<ValueType>*) & p_queryResults);
                if (p_exWorkSpace->m_offset == 0 && p_exWorkSpace->m_pi == 0)
                {
                    PrepareBitFlipPruneQueryState(p_exWorkSpace, queryResults);
                }
                bool foundResult = false;
                while (!foundResult && p_exWorkSpace->m_pi < p_exWorkSpace->m_postingIDs.size()) {

                    char* buffer = (char*)((p_exWorkSpace->m_pageBuffers[p_exWorkSpace->m_pi]).GetBuffer());
                    ListInfo* listInfo = static_cast<ListInfo*>(p_exWorkSpace->m_diskRequests[p_exWorkSpace->m_pi].m_payload);
                    // decompress posting list
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression && p_exWorkSpace->m_offset == 0)
                    {
                        DecompressPostingIterative();
                    }
                    ProcessPostingOffset();
                }
                return !(p_exWorkSpace->m_pi == p_exWorkSpace->m_postingIDs.size());
            }

            virtual bool SearchIterativeNext(ExtraWorkSpace* p_exWorkSpace,
                 QueryResult& p_query,
		 std::shared_ptr<VectorIndex> p_index)
            {
                if (p_exWorkSpace->m_loadPosting) {
                    SearchIndexWithoutParsing(p_exWorkSpace);
                    p_exWorkSpace->m_pi = 0;
                    p_exWorkSpace->m_offset = 0;
                    p_exWorkSpace->m_loadPosting = false;
                }

                return SearchNextInPosting(p_exWorkSpace, p_query, p_index);
            }

            std::string GetPostingListFullData(
                int postingListId,
                size_t p_postingListSize,
                Selection &p_selections,
                std::shared_ptr<VectorSet> p_fullVectors,
                bool p_enableDeltaEncoding = false,
                bool p_enablePostingListRearrange = false,
                const ValueType *headVector = nullptr)
            {
                std::string postingListFullData("");
                std::string vectors("");
                std::string vectorIDs("");
                size_t selectIdx = p_selections.lower_bound(postingListId);
                // iterate over all the vectors in the posting list
                for (int i = 0; i < p_postingListSize; ++i)
                {
                    if (p_selections[selectIdx].node != postingListId)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Selection ID NOT MATCH! node:%d offset:%zu\n", postingListId, selectIdx);
                        throw std::runtime_error("Selection ID mismatch");
                    }
                    std::string vectorID("");
                    std::string vector("");

                    int vid = p_selections[selectIdx++].tonode;
                    vectorID.append(reinterpret_cast<char *>(&vid), sizeof(int));

                    ValueType *p_vector = reinterpret_cast<ValueType *>(p_fullVectors->GetVector(vid));
                    if (p_enableDeltaEncoding)
                    {
                        DimensionType n = p_fullVectors->Dimension();
                        std::vector<ValueType> p_vector_delta(n);
                        for (auto j = 0; j < n; j++)
                        {
                            p_vector_delta[j] = p_vector[j] - headVector[j];
                        }
                        vector.append(reinterpret_cast<char *>(&p_vector_delta[0]), p_fullVectors->PerVectorDataSize());
                    }
                    else
                    {
                        vector.append(reinterpret_cast<char *>(p_vector), p_fullVectors->PerVectorDataSize());
                    }

                    if (p_enablePostingListRearrange)
                    {
                        vectorIDs += vectorID;
                        vectors += vector;
                    }
                    else
                    {
                        postingListFullData += (vectorID + vector);
                    }
                }
                if (p_enablePostingListRearrange)
                {
                    return vectors + vectorIDs;
                }
                return postingListFullData;
            }

            bool BuildIndex(std::shared_ptr<Helper::VectorSetReader>& p_reader, std::shared_ptr<VectorIndex> p_headIndex, Options& p_opt) {
                std::string outputFile = p_opt.m_indexDirectory + FolderSep + p_opt.m_ssdIndex;
                if (outputFile.empty())
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Output file can't be empty!\n");
                    return false;
                }

                int numThreads = p_opt.m_iSSDNumberOfThreads;
                int candidateNum = p_opt.m_internalResultNum;
                std::unordered_set<SizeType> headVectorIDS;
                if (p_opt.m_headIDFile.empty()) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Not found VectorIDTranslate!\n");
                    return false;
                }

                {
                    auto ptr = SPTAG::f_createIO();
                    if (ptr == nullptr || !ptr->Initialize((p_opt.m_indexDirectory + FolderSep +  p_opt.m_headIDFile).c_str(), std::ios::binary | std::ios::in)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "failed open VectorIDTranslate: %s\n", p_opt.m_headIDFile.c_str());
                        return false;
                    }

                    std::uint64_t vid;
                    while (ptr->ReadBinary(sizeof(vid), reinterpret_cast<char*>(&vid)) == sizeof(vid))
                    {
                        headVectorIDS.insert(static_cast<SizeType>(vid));
                    }
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Loaded %u Vector IDs\n", static_cast<uint32_t>(headVectorIDS.size()));
                }

                SizeType fullCount = 0;
                size_t vectorInfoSize = 0;
                {
                    auto fullVectors = p_reader->GetVectorSet();
                    fullCount = fullVectors->Count();
                    vectorInfoSize = fullVectors->PerVectorDataSize() + sizeof(int);
                }

                Selection selections(static_cast<size_t>(fullCount) * p_opt.m_replicaCount, p_opt.m_tmpdir);
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Full vector count:%d Edge bytes:%llu selection size:%zu, capacity size:%zu\n", fullCount, sizeof(Edge), selections.m_selections.size(), selections.m_selections.capacity());
                std::vector<std::atomic_int> replicaCount(fullCount);
                std::vector<std::atomic_int> postingListSize(p_headIndex->GetNumSamples());
                for (auto& pls : postingListSize) pls = 0;
                std::unordered_set<SizeType> emptySet;
                SizeType batchSize = (fullCount + p_opt.m_batches - 1) / p_opt.m_batches;

                auto t1 = std::chrono::high_resolution_clock::now();
                if (p_opt.m_batches > 1)
                {
                    if (selections.SaveBatch() != ErrorCode::Success)
                    {
                        return false;
                    }
                }
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Preparation done, start candidate searching.\n");
                    SizeType sampleSize = p_opt.m_samples;
                    std::vector<SizeType> samples(sampleSize, 0);
                    for (int i = 0; i < p_opt.m_batches; i++) {
                        SizeType start = i * batchSize;
                        SizeType end = min(start + batchSize, fullCount);
                        auto fullVectors = p_reader->GetVectorSet(start, end);
                        if (p_opt.m_distCalcMethod == DistCalcMethod::Cosine && !p_reader->IsNormalized() && !p_headIndex->m_pQuantizer) fullVectors->Normalize(p_opt.m_iSSDNumberOfThreads);

                        if (p_opt.m_batches > 1) {
                            if (selections.LoadBatch(static_cast<size_t>(start) * p_opt.m_replicaCount, static_cast<size_t>(end) * p_opt.m_replicaCount) != ErrorCode::Success)
                            {
                                return false;
                            }
                            emptySet.clear();
                            for (auto vid : headVectorIDS) {
                                if (vid >= start && vid < end) emptySet.insert(vid - start);
                            }
                        }
                        else {
                            emptySet = headVectorIDS;
                        }

                        int sampleNum = 0;
                        for (int j = start; j < end && sampleNum < sampleSize; j++)
                        {
                            if (headVectorIDS.count(j) == 0) samples[sampleNum++] = j - start;
                        }

                        float acc = 0;
#pragma omp parallel for schedule(dynamic)
                        for (int j = 0; j < sampleNum; j++)
                        {
                            COMMON::Utils::atomic_float_add(&acc, COMMON::TruthSet::CalculateRecall(p_headIndex.get(), fullVectors->GetVector(samples[j]), candidateNum));
                        }
                        acc = acc / sampleNum;
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Batch %d vector(%d,%d) loaded with %d vectors (%zu) HeadIndex acc @%d:%f.\n", i, start, end, fullVectors->Count(), selections.m_selections.size(), candidateNum, acc);

                        p_headIndex->ApproximateRNG(fullVectors, emptySet, candidateNum, selections.m_selections.data(), p_opt.m_replicaCount, numThreads, p_opt.m_gpuSSDNumTrees, p_opt.m_gpuSSDLeafSize, p_opt.m_rngFactor, p_opt.m_numGPUs);
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Batch %d finished!\n", i);

                        for (SizeType j = start; j < end; j++) {
                            replicaCount[j] = 0;
                            size_t vecOffset = j * (size_t)p_opt.m_replicaCount;
                            if (headVectorIDS.count(j) == 0) {
                                for (int resNum = 0; resNum < p_opt.m_replicaCount && selections[vecOffset + resNum].node != INT_MAX; resNum++) {
                                    ++postingListSize[selections[vecOffset + resNum].node];
                                    selections[vecOffset + resNum].tonode = j;
                                    ++replicaCount[j];
                                }
                            }
                        }

                        if (p_opt.m_batches > 1)
                        {
                            if (selections.SaveBatch() != ErrorCode::Success)
                            {
                                return false;
                            }
                        }
                    }
                }
                auto t2 = std::chrono::high_resolution_clock::now();
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Searching replicas ended. Search Time: %.2lf mins\n", ((double)std::chrono::duration_cast<std::chrono::seconds>(t2 - t1).count()) / 60.0);

                if (p_opt.m_batches > 1)
                {
                    if (selections.LoadBatch(0, static_cast<size_t>(fullCount) * p_opt.m_replicaCount) != ErrorCode::Success)
                    {
                        return false;
                    }
                }

                // Sort results either in CPU or GPU
                VectorIndex::SortSelections(&selections.m_selections);

                auto t3 = std::chrono::high_resolution_clock::now();
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Time to sort selections:%.2lf sec.\n", ((double)std::chrono::duration_cast<std::chrono::seconds>(t3 - t2).count()) + ((double)std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count()) / 1000);

                int postingSizeLimit = INT_MAX;
                if (p_opt.m_postingPageLimit > 0)
                {
                    p_opt.m_postingPageLimit = max(p_opt.m_postingPageLimit, static_cast<int>((p_opt.m_postingVectorLimit * vectorInfoSize + PageSize - 1) / PageSize));
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Build index with posting page limit:%d\n", p_opt.m_postingPageLimit);
                    postingSizeLimit = static_cast<int>(p_opt.m_postingPageLimit * PageSize / vectorInfoSize);
                }

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Posting size limit: %d\n", postingSizeLimit);

                {
                    std::vector<int> replicaCountDist(p_opt.m_replicaCount + 1, 0);
                    for (int i = 0; i < replicaCount.size(); ++i)
                    {
                        if (headVectorIDS.count(i) > 0) continue;
                        ++replicaCountDist[replicaCount[i]];
                    }

                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Before Posting Cut:\n");
                    for (int i = 0; i < replicaCountDist.size(); ++i)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Replica Count Dist: %d, %d\n", i, replicaCountDist[i]);
                    }
                }

#pragma omp parallel for schedule(dynamic)
                for (int i = 0; i < postingListSize.size(); ++i)
                {
                    if (postingListSize[i] <= postingSizeLimit) continue;

                    std::size_t selectIdx = std::lower_bound(selections.m_selections.begin(), selections.m_selections.end(), i, Selection::g_edgeComparer) - selections.m_selections.begin();

                    for (size_t dropID = postingSizeLimit; dropID < postingListSize[i]; ++dropID)
                    {
                        int tonode = selections.m_selections[selectIdx + dropID].tonode;
                        --replicaCount[tonode];
                    }
                    postingListSize[i] = postingSizeLimit;
                }

                if (p_opt.m_outputEmptyReplicaID)
                {
                    std::vector<int> replicaCountDist(p_opt.m_replicaCount + 1, 0);
                    auto ptr = SPTAG::f_createIO();
                    if (ptr == nullptr || !ptr->Initialize("EmptyReplicaID.bin", std::ios::binary | std::ios::out)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Fail to create EmptyReplicaID.bin!\n");
                        return false;
                    }
                    for (int i = 0; i < replicaCount.size(); ++i)
                    {
                        if (headVectorIDS.count(i) > 0) continue;

                        ++replicaCountDist[replicaCount[i]];

                        if (replicaCount[i] < 2)
                        {
                            long long vid = i;
                            if (ptr->WriteBinary(sizeof(vid), reinterpret_cast<char*>(&vid)) != sizeof(vid)) {
                                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failt to write EmptyReplicaID.bin!");
                                return false;
                            }
                        }
                    }

                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "After Posting Cut:\n");
                    for (int i = 0; i < replicaCountDist.size(); ++i)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Replica Count Dist: %d, %d\n", i, replicaCountDist[i]);
                    }
                }

                auto t4 = std::chrono::high_resolution_clock::now();
                SPTAGLIB_LOG(SPTAG::Helper::LogLevel::LL_Info, "Time to perform posting cut:%.2lf sec.\n", ((double)std::chrono::duration_cast<std::chrono::seconds>(t4 - t3).count()) + ((double)std::chrono::duration_cast<std::chrono::milliseconds>(t4 - t3).count()) / 1000);

                // number of posting lists per file
                size_t postingFileSize = (postingListSize.size() + p_opt.m_ssdIndexFileNum - 1) / p_opt.m_ssdIndexFileNum;
                std::vector<size_t> selectionsBatchOffset(p_opt.m_ssdIndexFileNum + 1, 0);
                for (int i = 0; i < p_opt.m_ssdIndexFileNum; i++) {
                    size_t curPostingListEnd = min(postingListSize.size(), (i + 1) * postingFileSize);
                    selectionsBatchOffset[i + 1] = std::lower_bound(selections.m_selections.begin(), selections.m_selections.end(), (SizeType)curPostingListEnd, Selection::g_edgeComparer) - selections.m_selections.begin();
                }

                if (p_opt.m_ssdIndexFileNum > 1)
                {
                    if (selections.SaveBatch() != ErrorCode::Success)
                    {
                        return false;
                    }
                }

                auto fullVectors = p_reader->GetVectorSet();
                if (p_opt.m_distCalcMethod == DistCalcMethod::Cosine && !p_reader->IsNormalized() && !p_headIndex->m_pQuantizer) fullVectors->Normalize(p_opt.m_iSSDNumberOfThreads);

                // iterate over files
                for (int i = 0; i < p_opt.m_ssdIndexFileNum; i++) {
                    size_t curPostingListOffSet = i * postingFileSize;
                    size_t curPostingListEnd = min(postingListSize.size(), (i + 1) * postingFileSize);
                    // postingListSize: number of vectors in the posting list, type vector<int>
                    std::vector<int> curPostingListSizes(
                        postingListSize.begin() + curPostingListOffSet,
                        postingListSize.begin() + curPostingListEnd);

                    std::vector<size_t> curPostingListBytes(curPostingListSizes.size());
                    
                    if (p_opt.m_ssdIndexFileNum > 1)
                    {
                        if (selections.LoadBatch(selectionsBatchOffset[i], selectionsBatchOffset[i + 1]) != ErrorCode::Success)
                        {
                            return false;
                        }
                    }
                    // create compressor
                    if (p_opt.m_enableDataCompression && i == 0)
                    {
                        m_pCompressor = std::make_unique<Compressor>(p_opt.m_zstdCompressLevel, p_opt.m_dictBufferCapacity);
                        // train dict
                        if (p_opt.m_enableDictTraining) {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Training dictionary...\n");
                            std::string samplesBuffer("");
                            std::vector<size_t> samplesSizes;
                            for (int j = 0; j < curPostingListSizes.size(); j++) {
                                if (curPostingListSizes[j] == 0) {
                                    continue;
                                }
                                ValueType* headVector = nullptr;
                                if (p_opt.m_enableDeltaEncoding)
                                {
                                    headVector = (ValueType*)p_headIndex->GetSample(j);
                                }
                                std::string postingListFullData = GetPostingListFullData(
                                    j, curPostingListSizes[j], selections, fullVectors, p_opt.m_enableDeltaEncoding, p_opt.m_enablePostingListRearrange, headVector);

                                samplesBuffer += postingListFullData;
                                samplesSizes.push_back(postingListFullData.size());
                                if (samplesBuffer.size() > p_opt.m_minDictTraingBufferSize) break;
                            }
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Using the first %zu postingLists to train dictionary... \n", samplesSizes.size());
                            std::size_t dictSize = m_pCompressor->TrainDict(samplesBuffer, &samplesSizes[0], (unsigned int)samplesSizes.size());
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Dictionary trained, dictionary size: %zu \n", dictSize);
                        }
                    }

                    if (p_opt.m_enableDataCompression) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Getting compressed size of each posting list...\n");
#pragma omp parallel for schedule(dynamic)
                        for (int j = 0; j < curPostingListSizes.size(); j++) 
                        {
                            SizeType postingListId = j + (SizeType)curPostingListOffSet;
                            // do not compress if no data
                            if (postingListSize[postingListId] == 0) {
                                curPostingListBytes[j] = 0;
                                continue;
                            }
                            ValueType* headVector = nullptr;
                            if (p_opt.m_enableDeltaEncoding)
                            {
                                headVector = (ValueType*)p_headIndex->GetSample(postingListId);
                            }
                            std::string postingListFullData = GetPostingListFullData(
                                postingListId, postingListSize[postingListId], selections, fullVectors, p_opt.m_enableDeltaEncoding, p_opt.m_enablePostingListRearrange, headVector);
                            size_t sizeToCompress = postingListSize[postingListId] * vectorInfoSize;
                            if (sizeToCompress != postingListFullData.size()) {
                                SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Size to compress NOT MATCH! PostingListFullData size: %zu sizeToCompress: %zu \n", postingListFullData.size(), sizeToCompress);
                            }
                            curPostingListBytes[j] = m_pCompressor->GetCompressedSize(postingListFullData, p_opt.m_enableDictTraining);
                            if (postingListId % 10000 == 0 || curPostingListBytes[j] > static_cast<uint64_t>(p_opt.m_postingPageLimit) * PageSize) {
                                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Posting list %d/%d, compressed size: %d, compression ratio: %.4f\n", postingListId, postingListSize.size(), curPostingListBytes[j], curPostingListBytes[j] / float(sizeToCompress));
                            }
                        }
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Getted compressed size for all the %d posting lists in SSD Index file %d.\n", curPostingListBytes.size(), i);
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Mean compressed size: %.4f \n", std::accumulate(curPostingListBytes.begin(), curPostingListBytes.end(), 0.0) / curPostingListBytes.size());
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Mean compression ratio: %.4f \n", std::accumulate(curPostingListBytes.begin(), curPostingListBytes.end(), 0.0) / (std::accumulate(curPostingListSizes.begin(), curPostingListSizes.end(), 0.0) * vectorInfoSize));
                    }
                    else {
                        for (int j = 0; j < curPostingListSizes.size(); j++)
                        {
                            curPostingListBytes[j] = curPostingListSizes[j] * vectorInfoSize;
                        }
                    }

                    std::unique_ptr<int[]> postPageNum;
                    std::unique_ptr<std::uint16_t[]> postPageOffset;
                    std::vector<int> postingOrderInIndex;
                    SelectPostingOffset(curPostingListBytes, postPageNum, postPageOffset, postingOrderInIndex);

                    OutputSSDIndexFile((i == 0) ? outputFile : outputFile + "_" + std::to_string(i),
                        p_opt.m_enableDeltaEncoding,
                        p_opt.m_enablePostingListRearrange,
                        p_opt.m_enableDataCompression,
                        p_opt.m_enableDictTraining,
                        vectorInfoSize,
                        curPostingListSizes,
                        curPostingListBytes,
                        p_headIndex,
                        selections,
                        postPageNum,
                        postPageOffset,
                        postingOrderInIndex,
                        fullVectors,
                        curPostingListOffSet);
                }

                auto t5 = std::chrono::high_resolution_clock::now();
                auto elapsedSeconds = std::chrono::duration_cast<std::chrono::seconds>(t5 - t1).count();
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Total used time: %.2lf minutes (about %.2lf hours).\n", elapsedSeconds / 60.0, elapsedSeconds / 3600.0);
             
                return true;
            }

            virtual bool CheckValidPosting(SizeType postingID)
            {
                return m_listInfos[postingID].listEleCount != 0;
            }


            virtual ErrorCode GetPostingDebug(ExtraWorkSpace* p_exWorkSpace, std::shared_ptr<VectorIndex> p_index, SizeType vid, std::vector<SizeType>& VIDs, std::shared_ptr<VectorSet>& vecs)
            {
                VIDs.clear();

                SizeType curPostingID = vid;
                ListInfo* listInfo = &(m_listInfos[curPostingID]);
                VIDs.resize(listInfo->listEleCount);
                ByteArray vector_array = ByteArray::Alloc(sizeof(ValueType) * listInfo->listEleCount * m_iDataDimension);
                vecs.reset(new BasicVectorSet(vector_array, GetEnumValueType<ValueType>(), m_iDataDimension, listInfo->listEleCount));

                int fileid = m_oneContext ? 0 : curPostingID / m_listPerFile;

#ifndef BATCH_READ
                Helper::DiskIO* indexFile = m_indexFiles[fileid].get();
#endif

                size_t totalBytes = (static_cast<size_t>(listInfo->listPageCount) << PageSizeEx);
                char* buffer = (char*)((p_exWorkSpace->m_pageBuffers[0]).GetBuffer());
                if (totalBytes > p_exWorkSpace->m_pageBuffers[0].GetPageSize()) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "PostingList %d read buffer overflow risk. required=%zu buffer=%zu.\n",
                        static_cast<int>(curPostingID), totalBytes, p_exWorkSpace->m_pageBuffers[0].GetPageSize());
                    return ErrorCode::Fail;
                }

#ifdef ASYNC_READ       
                auto& request = p_exWorkSpace->m_diskRequests[0];
                request.m_offset = listInfo->listOffset;
                request.m_readSize = totalBytes;
                request.m_buffer = buffer;
                request.m_status = (fileid << 16) | p_exWorkSpace->m_spaceID;
                request.m_payload = (void*)listInfo;
                request.m_success = false;

#ifdef BATCH_READ // async batch read
                request.m_callback = [&p_exWorkSpace, &vecs, &VIDs, &p_index, &request, this](bool success)
                {
                    char* buffer = request.m_buffer;
                    ListInfo* listInfo = (ListInfo*)(request.m_payload);

                    // decompress posting list
                    char* p_postingListFullData = buffer + listInfo->pageOffset;
                    if (m_enableDataCompression)
                    {
                        DecompressPosting();
                    }

                    for (int i = 0; i < listInfo->listEleCount; i++) 
                    {
                            uint64_t offsetVectorID, offsetVector; 
                            (this->*m_parsePosting)(offsetVectorID, offsetVector, i, listInfo->listEleCount); 
                            int vectorID = *(reinterpret_cast<int*>(p_postingListFullData + offsetVectorID)); 
                            (this->*m_parseEncoding)(p_index, listInfo, (ValueType*)(p_postingListFullData + offsetVector)); 
                            VIDs[i] = vectorID;
                            auto outVec = vecs->GetVector(i);
                            memcpy(outVec, (void*)(p_postingListFullData + offsetVector), sizeof(ValueType) * m_iDataDimension);
                    } 
                };
#else // async read
                request.m_callback = [&p_exWorkSpace, &request](bool success)
                {
                    p_exWorkSpace->m_processIocp.push(&request);
                };

                ++unprocessed;
                if (!(indexFile->ReadFileAsync(request)))
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read file!\n");
                    unprocessed--;
                }
#endif
#else // sync read
                auto numRead = indexFile->ReadBinary(totalBytes, buffer, listInfo->listOffset);
                if (numRead != totalBytes) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "File %s read bytes, expected: %zu, acutal: %llu.\n", m_extraFullGraphFile.c_str(), totalBytes, numRead);
                    throw std::runtime_error("File read mismatch");
                }
                // decompress posting list
                char* p_postingListFullData = buffer + listInfo->pageOffset;
                if (m_enableDataCompression)
                {
                    DecompressPosting();
                }

                for (int i = 0; i < listInfo->listEleCount; i++) 
                {
                    uint64_t offsetVectorID, offsetVector;
                    (this->*m_parsePosting)(offsetVectorID, offsetVector, i, listInfo->listEleCount);
                    int vectorID = *(reinterpret_cast<int*>(p_postingListFullData + offsetVectorID));
                    (this->*m_parseEncoding)(p_index, listInfo, (ValueType*)(p_postingListFullData + offsetVector));
                    VIDs[i] = vectorID;
                    auto outVec = vecs->GetVector(i);
                    memcpy(outVec, (void*)(p_postingListFullData + offsetVector), sizeof(ValueType) * m_iDataDimension);
                }
#endif
                return ErrorCode::Success;
            }

        private:
            struct ListInfo
            {
                std::size_t listTotalBytes = 0;
                
                int listEleCount = 0;

                std::uint16_t listPageCount = 0;

                std::uint64_t listOffset = 0;

                std::uint16_t pageOffset = 0;
            };

            int LoadingHeadInfo(const std::string& p_file, int p_postingPageLimit, std::vector<ListInfo>& p_listInfos)
            {
                auto ptr = SPTAG::f_createIO();
                if (ptr == nullptr || !ptr->Initialize(p_file.c_str(), std::ios::binary | std::ios::in)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to open file: %s\n", p_file.c_str());
                    throw std::runtime_error("Failed open file in LoadingHeadInfo");
                }
                m_pCompressor = std::make_unique<Compressor>(); // no need compress level to decompress

                int m_listCount;
                int m_totalDocumentCount;
                int m_listPageOffset;

                if (ptr->ReadBinary(sizeof(m_listCount), reinterpret_cast<char*>(&m_listCount)) != sizeof(m_listCount)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                    throw std::runtime_error("Failed read file in LoadingHeadInfo");
                }
                if (ptr->ReadBinary(sizeof(m_totalDocumentCount), reinterpret_cast<char*>(&m_totalDocumentCount)) != sizeof(m_totalDocumentCount)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                    throw std::runtime_error("Failed read file in LoadingHeadInfo");
                }
                if (ptr->ReadBinary(sizeof(m_iDataDimension), reinterpret_cast<char*>(&m_iDataDimension)) != sizeof(m_iDataDimension)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                    throw std::runtime_error("Failed read file in LoadingHeadInfo");
                }
                if (ptr->ReadBinary(sizeof(m_listPageOffset), reinterpret_cast<char*>(&m_listPageOffset)) != sizeof(m_listPageOffset)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                    throw std::runtime_error("Failed read file in LoadingHeadInfo");
                }

                if (m_vectorInfoSize == 0) m_vectorInfoSize = m_iDataDimension * sizeof(ValueType) + sizeof(int);
                else if (m_vectorInfoSize != m_iDataDimension * sizeof(ValueType) + sizeof(int)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file! DataDimension and ValueType are not match!\n");
                    throw std::runtime_error("DataDimension and ValueType don't match in LoadingHeadInfo");
                }

                size_t totalListCount = p_listInfos.size();
                p_listInfos.resize(totalListCount + m_listCount);

                size_t totalListElementCount = 0;

                std::map<int, int> pageCountDist;

                size_t biglistCount = 0;
                size_t biglistElementCount = 0;
                int pageNum;
                for (int i = 0; i < m_listCount; ++i)
                {
                    ListInfo* listInfo = &(p_listInfos[totalListCount + i]);

                    if (m_enableDataCompression)
                    {
                        if (ptr->ReadBinary(sizeof(listInfo->listTotalBytes), reinterpret_cast<char*>(&(listInfo->listTotalBytes))) != sizeof(listInfo->listTotalBytes)) {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                            throw std::runtime_error("Failed read file in LoadingHeadInfo");
                        }
                    }
                    if (ptr->ReadBinary(sizeof(pageNum), reinterpret_cast<char*>(&(pageNum))) != sizeof(pageNum)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    if (ptr->ReadBinary(sizeof(listInfo->pageOffset), reinterpret_cast<char*>(&(listInfo->pageOffset))) != sizeof(listInfo->pageOffset)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    if (ptr->ReadBinary(sizeof(listInfo->listEleCount), reinterpret_cast<char*>(&(listInfo->listEleCount))) != sizeof(listInfo->listEleCount)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    if (ptr->ReadBinary(sizeof(listInfo->listPageCount), reinterpret_cast<char*>(&(listInfo->listPageCount))) != sizeof(listInfo->listPageCount)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    listInfo->listOffset = (static_cast<uint64_t>(m_listPageOffset + pageNum) << PageSizeEx);
                    if (!m_enableDataCompression)
                    {
                        listInfo->listTotalBytes = listInfo->listEleCount * m_vectorInfoSize;
                        listInfo->listEleCount = min(listInfo->listEleCount, (min(static_cast<int>(listInfo->listPageCount), p_postingPageLimit) << PageSizeEx) / m_vectorInfoSize);
                        listInfo->listPageCount = static_cast<std::uint16_t>(ceil((m_vectorInfoSize * listInfo->listEleCount + listInfo->pageOffset) * 1.0 / (1 << PageSizeEx)));
                    }
                    totalListElementCount += listInfo->listEleCount;
                    int pageCount = listInfo->listPageCount;

                    if (pageCount > 1)
                    {
                        ++biglistCount;
                        biglistElementCount += listInfo->listEleCount;
                    }

                    if (pageCountDist.count(pageCount) == 0)
                    {
                        pageCountDist[pageCount] = 1;
                    }
                    else
                    {
                        pageCountDist[pageCount] += 1;
                    }
                }

                if (m_enableDataCompression && m_enableDictTraining)
                {
                    size_t dictBufferSize;
                    if (ptr->ReadBinary(sizeof(size_t), reinterpret_cast<char*>(&dictBufferSize)) != sizeof(dictBufferSize)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    char* dictBuffer = new char[dictBufferSize];
                    if (ptr->ReadBinary(dictBufferSize, dictBuffer) != dictBufferSize) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file!\n");
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    try {
                        m_pCompressor->SetDictBuffer(std::string(dictBuffer, dictBufferSize));
                    }
                    catch (std::runtime_error& err) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read head info file: %s \n", err.what());
                        throw std::runtime_error("Failed read file in LoadingHeadInfo");
                    }
                    delete[] dictBuffer;
                }

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info,
                    "Finish reading header info, list count %d, total doc count %d, dimension %d, list page offset %d.\n",
                    m_listCount,
                    m_totalDocumentCount,
                    m_iDataDimension,
                    m_listPageOffset);

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info,
                    "Big page (>4K): list count %zu, total element count %zu.\n",
                    biglistCount,
                    biglistElementCount);

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Total Element Count: %llu\n", totalListElementCount);

                for (auto& ele : pageCountDist)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Page Count Dist: %d %d\n", ele.first, ele.second);
                }

                return m_listCount;
            }

            inline void ParsePostingListRearrange(uint64_t& offsetVectorID, uint64_t& offsetVector, int i, int eleCount)
            {
                offsetVectorID = (m_vectorInfoSize - sizeof(int)) * eleCount + sizeof(int) * i;
                offsetVector = (m_vectorInfoSize - sizeof(int)) * i;
            }

            inline void ParsePostingList(uint64_t& offsetVectorID, uint64_t& offsetVector, int i, int eleCount)
            {
                offsetVectorID = m_vectorInfoSize * i;
                offsetVector = offsetVectorID + sizeof(int);
            }

            inline void ParseDeltaEncoding(std::shared_ptr<VectorIndex>& p_index, ListInfo* p_info, ValueType* vector)
            {
                ValueType* headVector = (ValueType*)p_index->GetSample((SizeType)(p_info - m_listInfos.data()));
                COMMON::SIMDUtils::ComputeSum(vector, headVector, m_iDataDimension);
            }

            inline void ParseEncoding(std::shared_ptr<VectorIndex>& p_index, ListInfo* p_info, ValueType* vector) { }

            void SelectPostingOffset(
                const std::vector<size_t>& p_postingListBytes,
                std::unique_ptr<int[]>& p_postPageNum,
                std::unique_ptr<std::uint16_t[]>& p_postPageOffset,
                std::vector<int>& p_postingOrderInIndex)
            {
                p_postPageNum.reset(new int[p_postingListBytes.size()]);
                p_postPageOffset.reset(new std::uint16_t[p_postingListBytes.size()]);

                struct PageModWithID
                {
                    int id;

                    std::uint16_t rest;
                };

                struct PageModeWithIDCmp
                {
                    bool operator()(const PageModWithID& a, const PageModWithID& b) const
                    {
                        return a.rest == b.rest ? a.id < b.id : a.rest > b.rest;
                    }
                };

                std::set<PageModWithID, PageModeWithIDCmp> listRestSize;

                p_postingOrderInIndex.clear();
                p_postingOrderInIndex.reserve(p_postingListBytes.size());

                PageModWithID listInfo;
                for (size_t i = 0; i < p_postingListBytes.size(); ++i)
                {
                    if (p_postingListBytes[i] == 0)
                    {
                        continue;
                    }

                    listInfo.id = static_cast<int>(i);
                    listInfo.rest = static_cast<std::uint16_t>(p_postingListBytes[i] % PageSize);

                    listRestSize.insert(listInfo);
                }

                listInfo.id = -1;

                int currPageNum = 0;
                std::uint16_t currOffset = 0;

                while (!listRestSize.empty())
                {
                    listInfo.rest = PageSize - currOffset;
                    auto iter = listRestSize.lower_bound(listInfo); // avoid page-crossing
                    if (iter == listRestSize.end() || (listInfo.rest != PageSize && iter->rest == 0))
                    {
                        ++currPageNum;
                        currOffset = 0;
                    }
                    else
                    {
                        p_postPageNum[iter->id] = currPageNum;
                        p_postPageOffset[iter->id] = currOffset;

                        p_postingOrderInIndex.push_back(iter->id);

                        currOffset += iter->rest;
                        if (currOffset > PageSize)
                        {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Crossing extra pages\n");
                            throw std::runtime_error("Read too many pages");
                        }

                        if (currOffset == PageSize)
                        {
                            ++currPageNum;
                            currOffset = 0;
                        }

                        currPageNum += static_cast<int>(p_postingListBytes[iter->id] / PageSize);

                        listRestSize.erase(iter);
                    }
                }

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "TotalPageNumbers: %d, IndexSize: %llu\n", currPageNum, static_cast<uint64_t>(currPageNum) * PageSize + currOffset);
            }

            void OutputSSDIndexFile(const std::string& p_outputFile,
                bool p_enableDeltaEncoding,
                bool p_enablePostingListRearrange,
                bool p_enableDataCompression,
                bool p_enableDictTraining,
                size_t p_spacePerVector,
                const std::vector<int>& p_postingListSizes,
                const std::vector<size_t>& p_postingListBytes,
                std::shared_ptr<VectorIndex> p_headIndex,
                Selection& p_postingSelections,
                const std::unique_ptr<int[]>& p_postPageNum,
                const std::unique_ptr<std::uint16_t[]>& p_postPageOffset,
                const std::vector<int>& p_postingOrderInIndex,
                std::shared_ptr<VectorSet> p_fullVectors,
                size_t p_postingListOffset)
            {
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Start output...\n");

                auto t1 = std::chrono::high_resolution_clock::now();

                auto ptr = SPTAG::f_createIO();
                int retry = 3;
                // open file 
                while (retry > 0 && (ptr == nullptr || !ptr->Initialize(p_outputFile.c_str(), std::ios::binary | std::ios::out)))
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed open file %s, retrying...\n", p_outputFile.c_str());
                    retry--;
                }

                if (ptr == nullptr || !ptr->Initialize(p_outputFile.c_str(), std::ios::binary | std::ios::out)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed open file %s\n", p_outputFile.c_str());
                    throw std::runtime_error("Failed to open file for SSD index save");
                }
                // meta size of global info
                std::uint64_t listOffset = sizeof(int) * 4;
                // meta size of the posting lists
                listOffset += (sizeof(int) + sizeof(std::uint16_t) + sizeof(int) + sizeof(std::uint16_t)) * p_postingListSizes.size();
                // write listTotalBytes only when enabled data compression
                if (p_enableDataCompression)
                {
                    listOffset += sizeof(size_t) * p_postingListSizes.size();
                }

                // compression dict
                if (p_enableDataCompression && p_enableDictTraining)
                {
                    listOffset += sizeof(size_t);
                    listOffset += m_pCompressor->GetDictBuffer().size();
                }

                std::unique_ptr<char[]> paddingVals(new char[PageSize]);
                memset(paddingVals.get(), 0, sizeof(char) * PageSize);
                // paddingSize: bytes left in the last page
                std::uint64_t paddingSize = PageSize - (listOffset % PageSize);
                if (paddingSize == PageSize)
                {
                    paddingSize = 0;
                }
                else
                {
                    listOffset += paddingSize;
                }

                // Number of posting lists
                int i32Val = static_cast<int>(p_postingListSizes.size());
                if (ptr->WriteBinary(sizeof(i32Val), reinterpret_cast<char*>(&i32Val)) != sizeof(i32Val)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                    throw std::runtime_error("Failed to write SSDIndex File");
                }

                // Number of vectors
                i32Val = static_cast<int>(p_fullVectors->Count());
                if (ptr->WriteBinary(sizeof(i32Val), reinterpret_cast<char*>(&i32Val)) != sizeof(i32Val)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                    throw std::runtime_error("Failed to write SSDIndex File");
                }

                // Vector dimension
                i32Val = static_cast<int>(p_fullVectors->Dimension());
                if (ptr->WriteBinary(sizeof(i32Val), reinterpret_cast<char*>(&i32Val)) != sizeof(i32Val)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                    throw std::runtime_error("Failed to write SSDIndex File");
                }

                // Page offset of list content section
                i32Val = static_cast<int>(listOffset / PageSize);
                if (ptr->WriteBinary(sizeof(i32Val), reinterpret_cast<char*>(&i32Val)) != sizeof(i32Val)) {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                    throw std::runtime_error("Failed to write SSDIndex File");
                }

                // Meta of each posting list
                for (int i = 0; i < p_postingListSizes.size(); ++i)
                {
                    size_t postingListByte = 0;
                    int pageNum = 0; // starting page number
                    std::uint16_t pageOffset = 0;
                    int listEleCount = 0;
                    std::uint16_t listPageCount = 0;

                    if (p_postingListSizes[i] > 0)
                    {
                        pageNum = p_postPageNum[i];
                        pageOffset = static_cast<std::uint16_t>(p_postPageOffset[i]);
                        listEleCount = static_cast<int>(p_postingListSizes[i]);
                        postingListByte = p_postingListBytes[i];
                        listPageCount = static_cast<std::uint16_t>(postingListByte / PageSize);
                        if (0 != (postingListByte % PageSize))
                        {
                            ++listPageCount;
                        }
                    }
                    // Total bytes of the posting list, write only when enabled data compression
                    if (p_enableDataCompression && ptr->WriteBinary(sizeof(postingListByte), reinterpret_cast<char*>(&postingListByte)) != sizeof(postingListByte)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                    // Page number of the posting list
                    if (ptr->WriteBinary(sizeof(pageNum), reinterpret_cast<char*>(&pageNum)) != sizeof(pageNum)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                    // Page offset
                    if (ptr->WriteBinary(sizeof(pageOffset), reinterpret_cast<char*>(&pageOffset)) != sizeof(pageOffset)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                    // Number of vectors in the posting list
                    if (ptr->WriteBinary(sizeof(listEleCount), reinterpret_cast<char*>(&listEleCount)) != sizeof(listEleCount)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                    // Page count of the posting list
                    if (ptr->WriteBinary(sizeof(listPageCount), reinterpret_cast<char*>(&listPageCount)) != sizeof(listPageCount)) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                }
                // compression dict
                if (p_enableDataCompression && p_enableDictTraining)
                {
                    std::string dictBuffer = m_pCompressor->GetDictBuffer();
                    // dict size
                    size_t dictBufferSize = dictBuffer.size();
                    if (ptr->WriteBinary(sizeof(size_t), reinterpret_cast<char *>(&dictBufferSize)) != sizeof(dictBufferSize))
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                    // dict
                    if (ptr->WriteBinary(dictBuffer.size(), const_cast<char *>(dictBuffer.data())) != dictBuffer.size())
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                }

                // Write padding vals
                if (paddingSize > 0)
                {
                    if (ptr->WriteBinary(paddingSize, reinterpret_cast<char*>(paddingVals.get())) != paddingSize) {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                }

                if (static_cast<uint64_t>(ptr->TellP()) != listOffset)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "List offset not match!\n");
                    throw std::runtime_error("List offset mismatch");
                }

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "SubIndex Size: %llu bytes, %llu MBytes\n", listOffset, listOffset >> 20);

                listOffset = 0;

                std::uint64_t paddedSize = 0;
                // iterate over all the posting lists
                for (auto id : p_postingOrderInIndex)
                {
                    std::uint64_t targetOffset = static_cast<uint64_t>(p_postPageNum[id]) * PageSize + p_postPageOffset[id];
                    if (targetOffset < listOffset)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "List offset not match, targetOffset < listOffset!\n");
                        throw std::runtime_error("List offset mismatch");
                    }
                    // write padding vals before the posting list
                    if (targetOffset > listOffset)
                    {
                        if (targetOffset - listOffset > PageSize)
                        {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Padding size greater than page size!\n");
                            throw std::runtime_error("Padding size mismatch with page size");
                        }

                        if (ptr->WriteBinary(targetOffset - listOffset, reinterpret_cast<char*>(paddingVals.get())) != targetOffset - listOffset) {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                            throw std::runtime_error("Failed to write SSDIndex File");
                        }

                        paddedSize += targetOffset - listOffset;

                        listOffset = targetOffset;
                    }

                    if (p_postingListSizes[id] == 0)
                    {
                        continue;
                    }
                    int postingListId = id + (int)p_postingListOffset;
                    // get posting list full content and write it at once
                    ValueType *headVector = nullptr;
                    if (p_enableDeltaEncoding)
                    {
                        headVector = (ValueType *)p_headIndex->GetSample(postingListId);
                    }
                    std::string postingListFullData = GetPostingListFullData(
                        postingListId, p_postingListSizes[id], p_postingSelections, p_fullVectors, p_enableDeltaEncoding, p_enablePostingListRearrange, headVector);
                    size_t postingListFullSize = p_postingListSizes[id] * p_spacePerVector;
                    if (postingListFullSize != postingListFullData.size())
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "posting list full data size NOT MATCH! postingListFullData.size(): %zu postingListFullSize: %zu \n", postingListFullData.size(), postingListFullSize);
                        throw std::runtime_error("Posting list full size mismatch");
                    }
                    if (p_enableDataCompression)
                    {
                        std::string compressedData = m_pCompressor->Compress(postingListFullData, p_enableDictTraining);
                        size_t compressedSize = compressedData.size();
                        if (compressedSize != p_postingListBytes[id])
                        {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Compressed size NOT MATCH! compressed size:%zu, pre-calculated compressed size:%zu\n", compressedSize, p_postingListBytes[id]);
                            throw std::runtime_error("Compression size mismatch");
                        }
                        if (ptr->WriteBinary(compressedSize, compressedData.data()) != compressedSize)
                        {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                            throw std::runtime_error("Failed to write SSDIndex File");
                        }
                        listOffset += compressedSize;
                    }
                    else
                    {
                        if (ptr->WriteBinary(postingListFullSize, postingListFullData.data()) != postingListFullSize)
                        {
                            SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                            throw std::runtime_error("Failed to write SSDIndex File");
                        }
                        listOffset += postingListFullSize;
                    }
                }

                paddingSize = PageSize - (listOffset % PageSize);
                if (paddingSize == PageSize)
                {
                    paddingSize = 0;
                }
                else
                {
                    listOffset += paddingSize;
                    paddedSize += paddingSize;
                }

                if (paddingSize > 0)
                {
                    if (ptr->WriteBinary(paddingSize, reinterpret_cast<char *>(paddingVals.get())) != paddingSize)
                    {
                        SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to write SSDIndex File!");
                        throw std::runtime_error("Failed to write SSDIndex File");
                    }
                }

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Padded Size: %llu, final total size: %llu.\n", paddedSize, listOffset);

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Output done...\n");
                auto t2 = std::chrono::high_resolution_clock::now();
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Time to write results:%.2lf sec.\n", ((double)std::chrono::duration_cast<std::chrono::seconds>(t2 - t1).count()) + ((double)std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count()) / 1000);
            }

        private:
            inline void PrepareBitFlipPruneQueryState(ExtraWorkSpace* p_exWorkSpace, COMMON::QueryResultSet<ValueType>& queryResults) const
            {
                p_exWorkSpace->m_enableVectorBitFlipPrune = false;
                p_exWorkSpace->m_queryNorm2 = 0.0f;
                p_exWorkSpace->m_gainPrefixSumsEvenVID.clear();
                p_exWorkSpace->m_gainPrefixSumsOddVID.clear();
                p_exWorkSpace->m_flipCountHistogram.clear();
                p_exWorkSpace->m_pruneChecked = 0;
                p_exWorkSpace->m_prunePruned = 0;

                if (!m_enableVectorBitFlipPrune) return;
                if (m_distCalcMethod != DistCalcMethod::L2 && m_distCalcMethod != DistCalcMethod::InnerProduct) return;
                const bool useIntegralPath = std::is_integral<ValueType>::value;
                const bool useMantissaFloatPath = (std::is_same<ValueType, float>::value && m_isOnlyMantissa);
                const bool useSignedBitWeights = useMantissaFloatPath || (useIntegralPath && std::is_signed<ValueType>::value);
                if ((!useIntegralPath && !useMantissaFloatPath) || m_iDataDimension <= 0) return;

                const ValueType* queryTarget = queryResults.GetTarget();
                if (queryTarget == nullptr) return;

                float queryNorm2 = 0.0f;
                int bitWidth = useMantissaFloatPath ? m_mantissaBits : static_cast<int>(sizeof(ValueType) * 8);
                const float valueScale = useMantissaFloatPath ? std::ldexp(1.0f, m_exponent) : 1.0f;
                std::vector<float> deltaCandidatesEvenVID;
                std::vector<float> deltaCandidatesOddVID;
                deltaCandidatesEvenVID.reserve(static_cast<size_t>(m_iDataDimension) * static_cast<size_t>(bitWidth));
                deltaCandidatesOddVID.reserve(static_cast<size_t>(m_iDataDimension) * static_cast<size_t>(bitWidth));
                for (int di = 0; di < m_iDataDimension; ++di)
                {
                    float q = static_cast<float>(queryTarget[di]);
                    queryNorm2 += q * q;
                    for (int bi = 0; bi < bitWidth; ++bi)
                    {
                        // bi is the physical bit index in the stored code (LSB=0).
                        // For signed representations (Int8 / signed mantissa), the top bit is sign bit.
                        float bitWeight = std::ldexp(1.0f, bi) * valueScale;
                        if (useSignedBitWeights && bi == bitWidth - 1)
                        {
                            bitWeight = -bitWeight;
                        }
                        // Delta view: delta = q^T v' - q^T v.
                        // Direction constraint by VID parity:
                        // even VID -> 0->1 only => delta = +q*weight
                        // odd  VID -> 1->0 only => delta = -q*weight
                        // Without direction constraint, use most optimistic delta among both flip directions.
                        float deltaEvenVID = m_enableDirectionConstraint ? (q * bitWeight) : (-std::fabs(q * bitWeight));
                        float deltaOddVID = m_enableDirectionConstraint ? (-q * bitWeight) : (-std::fabs(q * bitWeight));
                        if (deltaEvenVID < 0.0f)
                        {
                            deltaCandidatesEvenVID.emplace_back(deltaEvenVID);
                        }
                        if (deltaOddVID < 0.0f)
                        {
                            deltaCandidatesOddVID.emplace_back(deltaOddVID);
                        }
                    }
                }

                // Ascending order keeps most-negative deltas first.
                std::sort(deltaCandidatesEvenVID.begin(), deltaCandidatesEvenVID.end(), std::less<float>());
                std::sort(deltaCandidatesOddVID.begin(), deltaCandidatesOddVID.end(), std::less<float>());

                p_exWorkSpace->m_gainPrefixSumsEvenVID.reserve(deltaCandidatesEvenVID.size() + 1);
                p_exWorkSpace->m_gainPrefixSumsEvenVID.emplace_back(0.0f);
                float prefixEven = 0.0f;
                for (float d : deltaCandidatesEvenVID)
                {
                    prefixEven += d;
                    p_exWorkSpace->m_gainPrefixSumsEvenVID.emplace_back(prefixEven);
                }

                p_exWorkSpace->m_gainPrefixSumsOddVID.reserve(deltaCandidatesOddVID.size() + 1);
                p_exWorkSpace->m_gainPrefixSumsOddVID.emplace_back(0.0f);
                float prefixOdd = 0.0f;
                for (float d : deltaCandidatesOddVID)
                {
                    prefixOdd += d;
                    p_exWorkSpace->m_gainPrefixSumsOddVID.emplace_back(prefixOdd);
                }

                const int maxPossibleFlipCount = m_iDataDimension * bitWidth;
                if (maxPossibleFlipCount >= 0)
                {
                    p_exWorkSpace->m_flipCountHistogram.assign(static_cast<size_t>(maxPossibleFlipCount) + 1, 0);
                }

                p_exWorkSpace->m_queryNorm2 = queryNorm2;
                p_exWorkSpace->m_enableVectorBitFlipPrune = true;
            }

            inline bool ShouldPruneByBitFlipBound(ExtraWorkSpace* p_exWorkSpace,
                COMMON::QueryResultSet<ValueType>& queryResults,
                ValueType* postingVector,
                int vectorId,
                float worstDist) const
            {
                if (!p_exWorkSpace->m_enableVectorBitFlipPrune || postingVector == nullptr) return false;

                const ValueType* queryTarget = queryResults.GetTarget();
                if (queryTarget == nullptr) return false;

                const bool useIntegralPath = std::is_integral<ValueType>::value;
                const bool useMantissaFloatPath = (std::is_same<ValueType, float>::value && m_isOnlyMantissa);
                if (!useIntegralPath && !useMantissaFloatPath) return false;

                float injectedDot = 0.0f;
                float exactV2 = 0.0f;
                int bitWidth = useMantissaFloatPath ? m_mantissaBits : static_cast<int>(sizeof(ValueType) * 8);
                const float valueScale = useMantissaFloatPath ? std::ldexp(1.0f, m_exponent) : 1.0f;
                int flippedBitCount = 0;
                const double pTarget = std::max(0.0, std::min(1.0, static_cast<double>(m_bitFlipPer8192) / 8192.0));
                const int totalBitCount = m_iDataDimension * bitWidth;
                double pAllowed = pTarget;
                const std::uint32_t mantissaMask = (bitWidth >= 32) ? 0xFFFFFFFFU : ((static_cast<std::uint32_t>(1) << bitWidth) - 1U);
                const std::uint32_t mantissaSignBit = static_cast<std::uint32_t>(1) << (bitWidth - 1);

                if (m_enableRandomBitFlipInjection && m_bitFlipPer8192 > 0 && totalBitCount > 0 && m_enableDirectionConstraint && m_enableDynamicFlipScale)
                {
                    int allowedBitCount = 0;
                    for (int dim = 0; dim < m_iDataDimension; ++dim)
                    {
                        std::uint32_t raw = 0;
                        if (useIntegralPath)
                        {
                            std::uint64_t raw64 = 0;
                            ValueType tmp = postingVector[dim];
                            std::memcpy(&raw64, &tmp, sizeof(ValueType));
                            raw = static_cast<std::uint32_t>(raw64);
                        }
                        else
                        {
                            const int32_t mantissa = static_cast<int32_t>(std::lrintf(static_cast<float>(postingVector[dim])));
                            raw = static_cast<std::uint32_t>(mantissa) & mantissaMask;
                        }
                        for (int bit = 0; bit < bitWidth; ++bit)
                        {
                            const std::uint32_t currentBit = (raw >> bit) & static_cast<std::uint32_t>(1);
                            const bool directionAllowed = ((vectorId & 1) == 0) ? (currentBit == 0) : (currentBit == 1);
                            if (directionAllowed) ++allowedBitCount;
                        }
                    }

                    if (allowedBitCount <= 0)
                    {
                        pAllowed = 0.0;
                    }
                    else
                    {
                        pAllowed = pTarget * static_cast<double>(totalBitCount) / static_cast<double>(allowedBitCount);
                        pAllowed = std::max(0.0, std::min(1.0, pAllowed));
                    }
                }

                for (int dim = 0; dim < m_iDataDimension; ++dim)
                {
                    float q = static_cast<float>(queryTarget[dim]);
                    float originalV = static_cast<float>(postingVector[dim]);
                    float cleanDistV = useMantissaFloatPath ? (originalV * valueScale) : originalV;
                    exactV2 += cleanDistV * cleanDistV;

                    ValueType dotValue = postingVector[dim];
                    float injectedDistV = cleanDistV;
                    if (m_enableRandomBitFlipInjection && m_bitFlipPer8192 > 0)
                    {
                        std::uint32_t raw = 0;
                        if (useIntegralPath)
                        {
                            std::uint64_t raw64 = 0;
                            std::memcpy(&raw64, &dotValue, sizeof(ValueType));
                            raw = static_cast<std::uint32_t>(raw64);
                        }
                        else
                        {
                            const int32_t mantissa = static_cast<int32_t>(std::lrintf(static_cast<float>(dotValue)));
                            raw = static_cast<std::uint32_t>(mantissa) & mantissaMask;
                        }
                        std::uint32_t mask = 0;
                        for (int bit = 0; bit < bitWidth; ++bit)
                        {
                            const std::uint32_t currentBit = (raw >> bit) & static_cast<std::uint32_t>(1);
                            const bool directionAllowed = m_enableDirectionConstraint
                                ? (((vectorId & 1) == 0) ? (currentBit == 0) : (currentBit == 1))
                                : true;
                            if (directionAllowed && ShouldInjectBitFlip(p_exWorkSpace->m_queryID, vectorId, dim, bit, pAllowed))
                            {
                                mask ^= (static_cast<std::uint32_t>(1) << bit);
                                ++flippedBitCount;
                            }
                        }
                        raw ^= mask;
                        if (useIntegralPath)
                        {
                            std::uint64_t raw64 = static_cast<std::uint64_t>(raw);
                            std::memcpy(&dotValue, &raw64, sizeof(ValueType));
                            injectedDistV = static_cast<float>(dotValue);
                        }
                        else
                        {
                            const std::uint32_t extended = (raw & mantissaSignBit) ? (raw | (~mantissaMask)) : raw;
                            const int32_t injectedMantissa = static_cast<int32_t>(extended);
                            injectedDistV = static_cast<float>(injectedMantissa) * valueScale;
                        }
                    }
                    injectedDot += q * injectedDistV;
                }

                if (!p_exWorkSpace->m_flipCountHistogram.empty())
                {
                    int bin = std::max(0, std::min(flippedBitCount, static_cast<int>(p_exWorkSpace->m_flipCountHistogram.size()) - 1));
                    p_exWorkSpace->m_flipCountHistogram[bin] += 1;
                }
                float observedDist = 0.0f;
                float deltaScale = 1.0f;
                if (m_distCalcMethod == DistCalcMethod::L2)
                {
                    // Delta view for L2:
                    //   observedDist := d' = q^2 + v^2 - 2 * q^T v'
                    //   d = d' + 2 * (q^T v' - q^T v)
                    observedDist = p_exWorkSpace->m_queryNorm2 + exactV2 - 2.0f * injectedDot;
                    deltaScale = 2.0f;
                }
                else if (m_distCalcMethod == DistCalcMethod::InnerProduct)
                {
                    // Current InnerProduct path uses cosine-kernel distance: d = base^2 - q^T v.
                    // Therefore: d = d' + (q^T v' - q^T v)
                    const float base = static_cast<float>(COMMON::Utils::GetBase<ValueType>());
                    observedDist = base * base - injectedDot;
                    deltaScale = 1.0f;
                }
                else
                {
                    return false;
                }

                // VID-parity specific prefix sums store negative deltas directly.
                int effectiveFlipCount = m_enableRandomBitFlipInjection ? flippedBitCount : 0;
                float bestDelta = 0.0f;
                const std::vector<float>& prefixSums = ((vectorId & 1) == 0)
                    ? p_exWorkSpace->m_gainPrefixSumsEvenVID
                    : p_exWorkSpace->m_gainPrefixSumsOddVID;
                effectiveFlipCount = std::max(0, effectiveFlipCount);
                if (!prefixSums.empty())
                {
                    effectiveFlipCount = std::min(effectiveFlipCount, static_cast<int>(prefixSums.size()) - 1);
                    bestDelta = prefixSums[effectiveFlipCount];
                }
                float lowerBoundDist = observedDist + deltaScale * bestDelta;
                return lowerBoundDist > worstDist;
            }

            inline bool ShouldInjectBitFlip(int queryId, int vectorId, int dim, int bit, double flipProbability) const
            {
                if (!m_enableRandomBitFlipInjection || m_bitFlipPer8192 <= 0) return false;
                const double p = std::max(0.0, std::min(1.0, flipProbability));
                if (p <= 0.0) return false;

                std::uint64_t x = m_bitFlipSeed;
                auto mix = [&x](std::uint64_t v)
                {
                    x ^= v + 0x9e3779b97f4a7c15ULL + (x << 6) + (x >> 2);
                };
                mix(static_cast<std::uint64_t>(queryId + 0x9e37));
                mix(static_cast<std::uint64_t>(vectorId + 0x85eb));
                mix(static_cast<std::uint64_t>(dim + 0xc2b2));
                mix(static_cast<std::uint64_t>(bit + 0x27d4));

                x ^= x >> 30;
                x *= 0xbf58476d1ce4e5b9ULL;
                x ^= x >> 27;
                x *= 0x94d049bb133111ebULL;
                x ^= x >> 31;

                const double u = (x >> 11) * (1.0 / 9007199254740992.0);
                return u < p;
            }

            inline float ComputePostingDistance(COMMON::QueryResultSet<ValueType>& queryResults,
                std::shared_ptr<VectorIndex>& p_index,
                ValueType* postingVector) const
            {
                const ValueType* queryTarget = queryResults.GetTarget();
                const ValueType* distancePostingVector = GetPostingVectorForDistanceComputation(postingVector);
                return p_index->ComputeDistance(queryTarget, distancePostingVector);
            }

            inline const ValueType* GetPostingVectorForDistanceComputation(ValueType* postingVector) const
            {
                if constexpr (std::is_same<ValueType, float>::value)
                {
                    if (m_isOnlyMantissa)
                    {
                        return reinterpret_cast<const ValueType*>(ConvertMantissaOnlyToFloatScale(postingVector));
                    }
                }
                return postingVector;
            }

            inline const float* ConvertMantissaOnlyToFloatScale(const ValueType* postingVector) const
            {
                thread_local std::vector<float> scaledPostingBuffer;
                scaledPostingBuffer.resize(m_iDataDimension);
                const float mantissaScale = std::ldexp(1.0f, m_exponent);
                for (int i = 0; i < m_iDataDimension; ++i)
                {
                    scaledPostingBuffer[i] = static_cast<float>(postingVector[i]) * mantissaScale;
                }
                return scaledPostingBuffer.data();
            }

            bool LoadBQThresholds(const std::string& indexDirectory)
            {
                if (m_iDataDimension <= 0)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Invalid data dimension for BQ: %d\n", m_iDataDimension);
                    return false;
                }

                std::string thresholdFile = m_bqThresholdFile.empty() ? (indexDirectory + FolderSep + "bq_thresholds.txt") : m_bqThresholdFile;
                std::ifstream in(thresholdFile);
                if (!in.is_open())
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot open BQ threshold file: %s\n", thresholdFile.c_str());
                    return false;
                }

                std::vector<float> values;
                values.reserve(m_iDataDimension);
                float v = 0.0f;
                while (in >> v)
                {
                    values.push_back(v);
                }

                if (static_cast<int>(values.size()) != m_iDataDimension)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "BQ threshold count mismatch. expected:%d actual:%zu file:%s\n",
                        m_iDataDimension, values.size(), thresholdFile.c_str());
                    return false;
                }

                m_bqThresholds.swap(values);
                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Loaded BQ thresholds (%zu dims) from %s\n", m_bqThresholds.size(), thresholdFile.c_str());
                return true;
            }
            
            std::string m_extraFullGraphFile;

            std::vector<ListInfo> m_listInfos;
            bool m_oneContext;

            std::vector<std::shared_ptr<Helper::DiskIO>> m_indexFiles;
            std::unique_ptr<Compressor> m_pCompressor;
            bool m_enableDeltaEncoding;
            bool m_enablePostingListRearrange;
            bool m_enableDataCompression;
            bool m_enableDictTraining;
            bool m_isBQ = false;
            DistCalcMethod m_distCalcMethod = DistCalcMethod::Undefined;
            bool m_enableVectorBitFlipPrune = false;
            bool m_enableRandomBitFlipInjection = false;
            bool m_enableDirectionConstraint = true;
            bool m_enableDynamicFlipScale = true;
            bool m_isOnlyMantissa = false;
            int m_exponent = -16;
            int m_mantissaBits = 16;
            int m_bitFlipPer8192 = 0;
            std::uint64_t m_bitFlipSeed = 20260317ULL;
            bool m_enableVectorPruneTrace = false;
            bool m_enableFANNSBreakdown = false;
            bool m_useFANNSISP = false;
            std::string m_vectorPruneTracePath;
            std::string m_bqThresholdFile;
            std::vector<float> m_bqThresholds;

            void (ExtraFullGraphSearcher<ValueType>::*m_parsePosting)(uint64_t&, uint64_t&, int, int);
            void (ExtraFullGraphSearcher<ValueType>::*m_parseEncoding)(std::shared_ptr<VectorIndex>&, ListInfo*, ValueType*);

            int m_vectorInfoSize = 0;
            int m_iDataDimension = 0;

            int m_totalListCount = 0;

            int m_listPerFile = 0;
            int m_rerankingNum = 0;
            double m_selectivity = 5.0;
        };
    } // namespace SPANN
} // namespace SPTAG

#endif // _SPTAG_SPANN_EXTRASEARCHER_H_
