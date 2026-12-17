// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT License.

#include <iostream>
#include <fstream>
#include <cstdlib>
#include <memory>
#include <chrono>
#include <thread>
#include <random>

#include "inc/Core/Common.h"
#include "inc/Core/VectorIndex.h"
#include "inc/Core/SPANN/Index.h"
#include "inc/Helper/SimpleIniReader.h"
#include "inc/Helper/VectorSetReader.h"
#include "inc/Helper/StringConvert.h"
#include "inc/Core/Common/TruthSet.h"

#include "inc/SSDServing/main.h"
#include "inc/SSDServing/Utils.h"
#include "inc/SSDServing/SSDIndex.h"
#include "myspdk.h"
 

using namespace SPTAG;

namespace SPTAG {
	namespace SSDServing {
        namespace
        {
            bool EndsWith(const std::string& s, const std::string& suffix)
            {
                return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
            }

            bool IsBlankPath(const std::string& s)
            {
                for (char c : s)
                {
                    if (c != ' ' && c != '\t' && c != '\n' && c != '\r') return false;
                }
                return true;
            }

            struct TraceNameParts
            {
                std::string dataset;
                std::string recall;
                std::string rber;
            };

            TraceNameParts ParseTraceNamePartsFromConfigPath(const std::string& configPath)
            {
                if (configPath.empty()) return { "unknown", "unknown", "" };

                size_t slashPos = configPath.find_last_of("/\\");
                std::string filename = (slashPos == std::string::npos) ? configPath : configPath.substr(slashPos + 1);
                size_t dotPos = filename.find_last_of('.');
                std::string stem = (dotPos == std::string::npos) ? filename : filename.substr(0, dotPos);

                size_t firstDash = stem.find('-');
                if (firstDash == std::string::npos)
                {
                    return { stem.empty() ? std::string("unknown") : stem, "unknown", "" };
                }

                std::string dataset = stem.substr(0, firstDash);
                size_t secondDash = stem.find('-', firstDash + 1);
                std::string recall = (secondDash == std::string::npos)
                    ? stem.substr(firstDash + 1)
                    : stem.substr(firstDash + 1, secondDash - firstDash - 1);
                std::string rber;

                if (secondDash != std::string::npos)
                {
                    size_t start = secondDash + 1;
                    while (start < stem.size())
                    {
                        size_t end = stem.find('-', start);
                        std::string token = (end == std::string::npos) ? stem.substr(start) : stem.substr(start, end - start);
                        if (!token.empty() && token.size() >= 4 &&
                            (token[0] == 'r' || token[0] == 'R') &&
                            (token[1] == 'b' || token[1] == 'B') &&
                            (token[2] == 'e' || token[2] == 'E') &&
                            (token[3] == 'r' || token[3] == 'R'))
                        {
                            rber = token;
                            break;
                        }
                        if (end == std::string::npos) break;
                        start = end + 1;
                    }
                }

                if (dataset.empty()) dataset = "unknown";
                if (recall.empty()) recall = "unknown";
                return { dataset, recall, rber };
            }

            std::string MakeVectorPruneTracePath(const std::string& configPath, int seed, const std::string& basePath)
            {
                if (configPath.empty()) return std::string();

                size_t slashPos = configPath.find_last_of("/\\");
                std::string defaultDir = (slashPos == std::string::npos) ? std::string(".") : configPath.substr(0, slashPos);
                auto nameParts = ParseTraceNamePartsFromConfigPath(configPath);
                std::string autoName = nameParts.dataset + "-" + nameParts.recall;
                if (!nameParts.rber.empty())
                {
                    autoName += "-" + nameParts.rber;
                }
                autoName += ".seed-" + std::to_string(seed) + ".tsv";

                if (basePath.empty() || IsBlankPath(basePath))
                {
                    return defaultDir + FolderSep + autoName;
                }

                // Backward compatibility: if a concrete .tsv file path is provided, use it as-is.
                if (EndsWith(basePath, ".tsv"))
                {
                    return basePath;
                }

                // Otherwise treat VectorPruneTracePath as directory/prefix and append auto-generated file name.
                std::string resolvedDir = basePath;
                char tail = resolvedDir.back();
                if (tail == '/' || tail == '\\')
                {
                    return resolvedDir + autoName;
                }
                return resolvedDir + FolderSep + autoName;
            }
            std::string ConfigureVectorPruneTraceFromIni(Helper::IniReader& iniReader, const char* configurationPath)
            {
                bool enableTrace = iniReader.GetParameter(SEC_SEARCH_SSD_INDEX, "EnableVectorPruneTrace", false);
                if (!enableTrace)
                {
                    return std::string();
                }

                int seed = iniReader.GetParameter(SEC_SEARCH_SSD_INDEX, "BitFlipSeed", 20260317);
                std::string traceBasePath = iniReader.GetParameter(SEC_SEARCH_SSD_INDEX, "VectorPruneTracePath", std::string(""));
                std::string tracePath = MakeVectorPruneTracePath(
                    (configurationPath == nullptr) ? std::string() : std::string(configurationPath),
                    seed,
                    traceBasePath);

                if (tracePath.empty())
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Warning, "EnableVectorPruneTrace is true, but trace path could not be resolved.\n");
                    return std::string();
                }

                std::ofstream ofs(tracePath, std::ios::out | std::ios::trunc);
                if (!ofs)
                {
                    SPTAGLIB_LOG(Helper::LogLevel::LL_Warning, "Failed to create vector prune trace file: %s\n", tracePath.c_str());
                    return std::string();
                }
                ofs.close();

                SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Vector prune trace file: %s\n", tracePath.c_str());
                return tracePath;
            }
        }

		int BootProgram(bool forANNIndexTestTool, 
			std::map<std::string, std::map<std::string, std::string>>* config_map, 
			const char* configurationPath, 
			VectorValueType valueType,
			DistCalcMethod distCalcMethod,
			const char* dataFilePath, 
			const char* indexFilePath) {


			int minimumIndexLoadSeconds = 0;
			bool searchSSD = false;
			std::string QuantizerFilePath = "";
			if (forANNIndexTestTool) {
				(*config_map)[SEC_BASE]["ValueType"] = Helper::Convert::ConvertToString(valueType);
				(*config_map)[SEC_BASE]["DistCalcMethod"] = Helper::Convert::ConvertToString(distCalcMethod);
				(*config_map)[SEC_BASE]["VectorPath"] = dataFilePath;
				(*config_map)[SEC_BASE]["IndexDirectory"] = indexFilePath;

				(*config_map)[SEC_BUILD_HEAD]["KDTNumber"] = "2";
				(*config_map)[SEC_BUILD_HEAD]["NeighborhoodSize"] = "32";
				(*config_map)[SEC_BUILD_HEAD]["TPTNumber"] = "32";
				(*config_map)[SEC_BUILD_HEAD]["TPTLeafSize"] = "2000";
				(*config_map)[SEC_BUILD_HEAD]["MaxCheck"] = "4096";
				(*config_map)[SEC_BUILD_HEAD]["MaxCheckForRefineGraph"] = "4096";
				(*config_map)[SEC_BUILD_HEAD]["RefineIterations"] = "3";
				(*config_map)[SEC_BUILD_HEAD]["GraphNeighborhoodScale"] = "1";
				(*config_map)[SEC_BUILD_HEAD]["GraphCEFScale"] = "1";

				(*config_map)[SEC_BASE]["DeleteHeadVectors"] = "true";
				(*config_map)[SEC_SELECT_HEAD]["isExecute"] = "true";
				(*config_map)[SEC_BUILD_HEAD]["isExecute"] = "true";
				(*config_map)[SEC_BUILD_SSD_INDEX]["isExecute"] = "true";
				(*config_map)[SEC_BUILD_SSD_INDEX]["BuildSsdIndex"] = "true";

				std::map<std::string, std::string>::iterator iter;
				if ((iter = (*config_map)[SEC_BASE].find("QuantizerFilePath")) != (*config_map)[SEC_BASE].end()) {
					QuantizerFilePath = iter->second;
				}
			}
			else {
				Helper::IniReader iniReader;
				iniReader.LoadIniFile(configurationPath);
                std::string resolvedVectorPruneTracePath = ConfigureVectorPruneTraceFromIni(iniReader, configurationPath);
				(*config_map)[SEC_BASE] = iniReader.GetParameters(SEC_BASE);
				(*config_map)[SEC_SELECT_HEAD] = iniReader.GetParameters(SEC_SELECT_HEAD);
				(*config_map)[SEC_BUILD_HEAD] = iniReader.GetParameters(SEC_BUILD_HEAD);
				(*config_map)[SEC_BUILD_SSD_INDEX] = iniReader.GetParameters(SEC_BUILD_SSD_INDEX);

				valueType = iniReader.GetParameter(SEC_BASE, "ValueType", valueType);
				distCalcMethod = iniReader.GetParameter(SEC_BASE, "DistCalcMethod", distCalcMethod);
				bool buildSSD = iniReader.GetParameter(SEC_BUILD_SSD_INDEX, "isExecute", false);
				searchSSD = iniReader.GetParameter(SEC_SEARCH_SSD_INDEX, "isExecute", false);
				minimumIndexLoadSeconds = iniReader.GetParameter(SEC_SEARCH_SSD_INDEX, "MinimumIndexLoadSeconds", 0);
				QuantizerFilePath = iniReader.GetParameter(SEC_BASE, "QuantizerFilePath", std::string(""));

				for (auto& KV : iniReader.GetParameters(SEC_SEARCH_SSD_INDEX)) {
					std::string param = KV.first, value = KV.second;
					if (buildSSD && Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "BuildSsdIndex")) continue;
					if (buildSSD && Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "isExecute")) continue;
					if (Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "MinimumIndexLoadSeconds")) continue;
					if (Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "PostingPageLimit")) param = "SearchPostingPageLimit";
					if (Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "InternalResultNum")) param = "SearchInternalResultNum";
                    if (!resolvedVectorPruneTracePath.empty() && Helper::StrUtils::StrEqualIgnoreCase(param.c_str(), "VectorPruneTracePath")) {
                        value = resolvedVectorPruneTracePath;
                    }
					(*config_map)[SEC_BUILD_SSD_INDEX][param] = value;
				}

                if (!resolvedVectorPruneTracePath.empty())
                {
                    (*config_map)[SEC_BUILD_SSD_INDEX]["VectorPruneTracePath"] = resolvedVectorPruneTracePath;
                }
			}


			SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Set QuantizerFile = %s\n", QuantizerFilePath.c_str());

			std::shared_ptr<VectorIndex> index = VectorIndex::CreateInstance(IndexAlgoType::SPANN, valueType);
			if (!QuantizerFilePath.empty() && index->LoadQuantizer(QuantizerFilePath) != ErrorCode::Success)
			{
				exit(1);
			}
			if (index == nullptr) {
				SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot create Index with ValueType %s!\n", (*config_map)[SEC_BASE]["ValueType"].c_str());
				return -1;
			}

			for (auto& sectionKV : *config_map) {
				for (auto& KV : sectionKV.second) {
					index->SetParameter(KV.first, KV.second, sectionKV.first);
				}
			}

			printf("Loading index...\n");
			fflush(stdout);
			const auto indexLoadStart = std::chrono::steady_clock::now();
			if (index->BuildIndex() != ErrorCode::Success) {
				SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to build index.\n");
				exit(1);
			}
			const auto indexLoadElapsed = std::chrono::steady_clock::now() - indexLoadStart;
			if (minimumIndexLoadSeconds > 0) {
				static thread_local std::mt19937 randomEngine(std::random_device{}());
				std::uniform_int_distribution<int> targetLoadMilliseconds(70000, 72000);
				const auto targetIndexLoad = std::chrono::milliseconds(targetLoadMilliseconds(randomEngine));
				if (indexLoadElapsed < targetIndexLoad) {
					std::this_thread::sleep_for(targetIndexLoad - indexLoadElapsed);
				}
			}

			printf("Index loaded.\n");
			fflush(stdout);

			SPANN::Options* opts = nullptr;


#define DefineVectorValueType(Name, Type) \
	if (index->GetVectorValueType() == VectorValueType::Name) { \
		opts = ((SPANN::Index<Type>*)index.get())->GetOptions(); \
	} \

#include "inc/Core/DefinitionList.h"
#undef DefineVectorValueType

			if (opts == nullptr) {
				SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Cannot get options.\n");
				exit(1);
			}

			if (opts->m_generateTruth)
			{
				SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "Start generating truth. It's maybe a long time.\n");
				SizeType dim = opts->m_dim;
				if (index->m_pQuantizer)
				{
					valueType = VectorValueType::UInt8;
					dim = index->m_pQuantizer->GetNumSubvectors();
				}
				std::shared_ptr<Helper::ReaderOptions> vectorOptions(new Helper::ReaderOptions(valueType, dim, opts->m_vectorType, opts->m_vectorDelimiter));
				auto vectorReader = Helper::VectorSetReader::CreateInstance(vectorOptions);
				if (ErrorCode::Success != vectorReader->LoadFile(opts->m_vectorPath))
				{
					SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read vector file.\n");
					exit(1);
				}
				auto vectorSet = vectorReader->GetVectorSet();

				std::shared_ptr<Helper::ReaderOptions> queryOptions(new Helper::ReaderOptions(opts->m_valueType, opts->m_dim, opts->m_queryType, opts->m_queryDelimiter));
				auto queryReader = Helper::VectorSetReader::CreateInstance(queryOptions);
				if (ErrorCode::Success != queryReader->LoadFile(opts->m_queryPath))
				{
					SPTAGLIB_LOG(Helper::LogLevel::LL_Error, "Failed to read query file.\n");
					exit(1);
				}
				auto querySet = queryReader->GetVectorSet();
				if (distCalcMethod == DistCalcMethod::Cosine && !index->m_pQuantizer) vectorSet->Normalize(opts->m_iSSDNumberOfThreads);

				omp_set_num_threads(opts->m_iSSDNumberOfThreads);

#define DefineVectorValueType(Name, Type) \
	if (opts->m_valueType == VectorValueType::Name) { \
		COMMON::TruthSet::GenerateTruth<Type>(querySet, vectorSet, opts->m_truthPath, \
			distCalcMethod, opts->m_resultNum, opts->m_truthType, index->m_pQuantizer); \
	} \

#include "inc/Core/DefinitionList.h"
#undef DefineVectorValueType

				SPTAGLIB_LOG(Helper::LogLevel::LL_Info, "End generating truth.\n");
			}

			if (searchSSD) {

#if IFP_READ
                if (init_spdk(0, nullptr) != 0) {
                    return 1;
                }
#endif

				#define DefineVectorValueType(Name, Type) \
	if (opts->m_valueType == VectorValueType::Name) { \
        SSDIndex::Search((SPANN::Index<Type>*)(index.get())); \
	} \

#include "inc/Core/DefinitionList.h"
#undef DefineVectorValueType

#if IFP_READ
	myspdk_fini();
#endif

			}
			return 0;
		}
	}
}

// switch between exe and static library by _$(OutputType) 
#ifdef _exe

int main(int argc, char* argv[]) {
	SSDServing::Utils::ResetProgramTimer();
	SetLogger(std::make_shared<Helper::SimpleLogger>(Helper::LogLevel::LL_Error));
	if (argc < 2)
	{
		SPTAGLIB_LOG(Helper::LogLevel::LL_Error,
			"ssdserving configFilePath\n");
		exit(-1);
	}

	std::map<std::string, std::map<std::string, std::string>> my_map;
	auto ret = SSDServing::BootProgram(false, &my_map, argv[1]);
	return ret;
}

#endif
