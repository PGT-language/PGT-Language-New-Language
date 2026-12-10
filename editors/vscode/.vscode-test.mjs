import { defineConfig } from '@vscode/test-cli';

const local = process.env.VSCODE_PATH;

export default defineConfig({
  files: 'out/test/**/*.test.js',
  ...(local ? { useInstallation: { fromPath: local } } : {}),
});
