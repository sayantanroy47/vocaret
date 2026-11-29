export interface ModelFile {
  name: string;
  path: string;
  bytes: number;
  parakeet: boolean;
}
export const root: string;
export const localDir: string;
export const modelDirs: string[];
export function findCli(): string | null;
export function listModels(): ModelFile[];
export function findModel(): string | null;
