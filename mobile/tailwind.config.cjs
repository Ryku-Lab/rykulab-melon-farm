module.exports = {
  darkMode: 'class',
  content: [
    './www/**/*.html',
    './www/**/*.js'
  ],
  safelist: [
    'text-rose-500', 'text-emerald-500', 'text-amber-500', 'text-sky-600', 'text-purple-600',
    'bg-emerald-500', 'bg-amber-500', 'bg-rose-500',
    'dark:text-sky-400', 'dark:text-purple-400',
    'is-today', 'selected', 'other-month'
  ],
  theme: {
    extend: {
      fontFamily: {
        display: ['Plus Jakarta Sans', 'sans-serif'],
        sans: ['DM Sans', 'sans-serif'],
        mono: ['JetBrains Mono', 'monospace']
      }
    }
  }
};
