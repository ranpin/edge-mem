#ifndef EDGE_MEM_APP_CLI_BACKUP_OPS_H
#define EDGE_MEM_APP_CLI_BACKUP_OPS_H

#include <iosfwd>
#include <string>
#include <vector>

class StorageManager;
class MemorySystem;

// 运维命令（app 层实现，不改 core 逻辑）：
//   export  —— 全量/按 owner、scope 过滤导出为 JSONL（含失效版本与版本链，便于备份/迁移）
//   import  —— 从 JSONL 导入；空库保 id 原样恢复，非空库自动重排 id 并重映射版本链；按当前
//              embedding 模型重新向量化；同内容/类型/owner/scope 的记录跳过（可重复导入）
//   remove  —— 批量删除（按 --owner / --scope / --source-session 过滤）+ WAL checkpoint + VACUUM
// 返回值：0 成功，1 失败，2 用法错误。所有函数失败时把原因写到 stderr。

int runExportCommand(const std::vector<std::string>& args, StorageManager& storage,
                     MemorySystem& mem, bool jsonOut);
int runImportCommand(const std::vector<std::string>& args, StorageManager& storage,
                     MemorySystem& mem, bool jsonOut);
int runBatchRemoveCommand(const std::vector<std::string>& args, StorageManager& storage,
                          bool jsonOut);

// 这些子命令的用法说明（写到 stderr）
void printBackupUsage(std::ostream& os);

#endif // EDGE_MEM_APP_CLI_BACKUP_OPS_H
